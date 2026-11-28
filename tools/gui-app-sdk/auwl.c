/*
 * auwl.c — see auwl.h for the contract.
 *
 * Provenance: protocol code factored from tools/tvui-prototype.c (sha256
 * ebda4405c7cabc1472765df60e4b27f1172c2a218d12a27c074b385edb403f1b):
 * struct msg/put32/put_str/m_init/m_word/m_str/m_send, send_sync, rd32,
 * handle_event (incl. NEED()), pump, roundtrip, the setup sequence in main()
 * (registry, BIND with advertised-version caps, surface + role, empty initial
 * xdg commit, tizen_policy, memfd pool, two buffers) and commit_surface.
 * Changes versus the prototype: state moved into struct auwl; callbacks
 * replace the built-in renderer/launcher; status codes instead of exit(); the
 * application-control poll fds were dropped; xdg_toplevel.configure and
 * wl_shell_surface.configure are parsed with truncation checks; a seat that
 * gains the keyboard capability after setup gets a keyboard; roundtrip and
 * configure waits are bounded by monotonic time; dispatch stops at the first
 * fatal event in a batch.
 */
#define _GNU_SOURCE
#include "auwl.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef SYS_memfd_create
#define SYS_memfd_create 385 /* ARM EABI number, as in the prototype */
#endif

#define AUWL_MAX_STR 200
#define SETUP_WAIT_MS 5000

/* ------------------------------------------------------------- wire format */

struct msg {
    unsigned char b[512];
    size_t o;
    uint16_t op;
};

static void put32(unsigned char *b, size_t *o, uint32_t v)
{
    memcpy(b + *o, &v, 4);
    *o += 4;
}

static void put_str(unsigned char *b, size_t *o, const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1;   /* callers bound s to AUWL_MAX_STR */
    put32(b, o, n);
    memcpy(b + *o, s, n);
    *o += n;
    while (*o & 3u)
        b[(*o)++] = 0;
}

static void m_init(struct msg *m, uint32_t obj, uint16_t op)
{
    m->o = 0;
    m->op = op;
    put32(m->b, &m->o, obj);
    put32(m->b, &m->o, 0);
}

static void m_word(struct msg *m, uint32_t v) { put32(m->b, &m->o, v); }
static void m_str(struct msg *m, const char *s) { put_str(m->b, &m->o, s); }

static int send_all(int fd, const unsigned char *b, size_t len, size_t sent)
{
    while (sent < len) {
        ssize_t n = send(fd, b + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int m_send(struct auwl *a, struct msg *m, int send_fd)
{
    uint32_t word = ((uint32_t)m->o << 16) | m->op;
    memcpy(m->b + 4, &word, 4);
    if (send_fd < 0)
        return send_all(a->fd, m->b, m->o, 0);
    struct iovec iov = { .iov_base = m->b, .iov_len = m->o };
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } u;
    memset(&u, 0, sizeof u);
    struct msghdr mh;
    memset(&mh, 0, sizeof mh);
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    mh.msg_control = u.buf;
    mh.msg_controllen = sizeof u.buf;
    struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &send_fd, sizeof(int));
    ssize_t n;
    do { n = sendmsg(a->fd, &mh, MSG_NOSIGNAL); } while (n < 0 && errno == EINTR);
    if (n <= 0) return -1;
    /* SCM_RIGHTS travels with the first bytes; finish a short write without it. */
    return send_all(a->fd, m->b, m->o, (size_t)n);
}

static uint32_t rd32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static int fail(struct auwl *a, int status, const char *fmt, ...)
{
    if (!a->failed) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(a->error, sizeof a->error, fmt, ap);
        va_end(ap);
        a->failed = 1;
        a->status = status;
        a->stop_reason = AUWL_STOP_ERROR;
        fprintf(stderr, "auwl: %s: %s\n", auwl_status_name(status), a->error);
    }
    a->running = 0;
    return status;
}

static int send_sync(struct auwl *a)
{
    a->id_cb = a->next_id++;
    struct msg m;
    m_init(&m, 1, 0);
    m_word(&m, a->id_cb);
    a->cb_pending = 1;
    return m_send(a, &m, -1);
}

static int request_keyboard(struct auwl *a)
{
    struct msg m;
    a->id_keyboard = a->next_id++;
    m_init(&m, a->id_seat, 1);
    m_word(&m, a->id_keyboard);
    if (m_send(a, &m, -1)) return -1;
    a->has_keyboard = 1;
    return 0;
}

/* ------------------------------------------------------------------ events */

static void handle_event(struct auwl *a, const unsigned char *msg, uint32_t size, uint32_t obj, uint32_t op)
{
    /* An event shorter than its arguments is a protocol error, not something to skip. */
#define NEED(n) do { if (size < (n)) { \
        fail(a, AUWL_E_PROTOCOL, "truncated event object=%u opcode=%u size=%u", obj, op, size); \
        return; } } while (0)
#define SEND_OR_FAIL(m) do { if (m_send(a, (m), -1)) { fail(a, AUWL_E_SEND, "send failed"); return; } } while (0)
    struct msg m;
    if (obj == 1 && op == 0) {                         /* wl_display.error */
        if (size >= 20) {
            uint32_t n = rd32(msg + 16);
            if (n && n <= size - 20) {
                fail(a, AUWL_E_PROTOCOL, "display error object=%u code=%u message=%.*s",
                     rd32(msg + 8), rd32(msg + 12), (int)(n > 100 ? 100 : n), (const char *)msg + 20);
                return;
            }
        }
        fail(a, AUWL_E_PROTOCOL, "display error (unparsed, size=%u)", size);
    } else if (obj == 1 && op == 1) {                  /* wl_display.delete_id */
        NEED(12);
    } else if (a->id_registry && obj == a->id_registry && op == 0) {
        NEED(20);
        uint32_t name = rd32(msg + 8);
        uint32_t slen = rd32(msg + 12);
        /* Bound before rounding or indexing: slen is a wire value. */
        if (!slen || slen > size - 20 || msg[16 + slen - 1] != 0) {
            fail(a, AUWL_E_PROTOCOL, "invalid registry interface string");
            return;
        }
        uint32_t padded = (slen + 3) & ~3u;
        NEED(16 + padded + 4);
        char iface[128];
        uint32_t copy = slen < sizeof iface ? slen : sizeof iface - 1;
        memcpy(iface, msg + 16, copy);
        iface[copy] = 0;
        uint32_t version = rd32(msg + 16 + padded);
        if (!strcmp(iface, "wl_compositor")) { a->name_compositor = name; a->ver_compositor = version; }
        else if (!strcmp(iface, "wl_shm")) a->name_shm = name;
        else if (!strcmp(iface, "wl_shell")) a->name_shell = name;
        else if (!strcmp(iface, "xdg_wm_base")) a->name_xdg_wm = name;
        else if (!strcmp(iface, "wl_seat")) { a->name_seat = name; a->ver_seat = version; }
        else if (!strcmp(iface, "tizen_policy") && version >= 7) a->name_policy = name; /* opcode 39 needs v7 */
    } else if (a->id_registry && obj == a->id_registry && op == 1) {
        NEED(12);   /* global_remove: globals used here are not expected to vanish; ignored */
    } else if (a->id_cb && obj == a->id_cb && op == 0) {
        a->cb_pending = 0;
    } else if (a->id_shell_surface && obj == a->id_shell_surface && op == 0) {   /* ping */
        NEED(12);
        m_init(&m, a->id_shell_surface, 0);
        m_word(&m, rd32(msg + 8));
        SEND_OR_FAIL(&m);
        a->pings++;
    } else if (a->id_shell_surface && obj == a->id_shell_surface && op == 1) {   /* configure */
        NEED(20);   /* edges, width, height: advisory; the buffer size is fixed */
    } else if (a->id_xdg_wm && obj == a->id_xdg_wm && op == 0) {                 /* ping */
        NEED(12);
        m_init(&m, a->id_xdg_wm, 3);
        m_word(&m, rd32(msg + 8));
        SEND_OR_FAIL(&m);
        a->pings++;
    } else if (a->id_xdg_surface && obj == a->id_xdg_surface && op == 0) {       /* configure */
        NEED(12);
        m_init(&m, a->id_xdg_surface, 4);
        m_word(&m, rd32(msg + 8));
        SEND_OR_FAIL(&m);
        a->xdg_configured = 1;
        a->configures++;
        a->dirty = 1;    /* a configure must be answered by a commit; the next frame does that */
    } else if (a->id_xdg_toplevel && obj == a->id_xdg_toplevel && op == 0) {     /* toplevel configure */
        NEED(20);
        uint32_t alen = rd32(msg + 16);
        if (alen > size - 20) { fail(a, AUWL_E_PROTOCOL, "xdg_toplevel.configure states array overruns event"); return; }
        int32_t w, h;
        memcpy(&w, msg + 8, 4);
        memcpy(&h, msg + 12, 4);
        a->suggested_w = w > 0 ? w : 0;
        a->suggested_h = h > 0 ? h : 0;
    } else if (a->id_xdg_toplevel && obj == a->id_xdg_toplevel && op == 1) {     /* close */
        if (a->running) a->stop_reason = AUWL_STOP_CLOSE;
        a->running = 0;
    } else if (a->id_seat && obj == a->id_seat && op == 0) {
        NEED(12);
        a->seat_caps = rd32(msg + 8);
        /* Keyboard appearing after setup (hotplug): ask for it then. A
         * keyboard that disappears simply stops sending key events. */
        if (a->setup_done && (a->seat_caps & 2) && !a->id_keyboard && request_keyboard(a))
            fail(a, AUWL_E_SEND, "get_keyboard send failed");
    } else if (op == 0 && obj && (obj == a->id_buffers[0] || obj == a->id_buffers[1])) {
        int slot = obj == a->id_buffers[0] ? 0 : 1;
        a->buffer_busy[slot] = 0;
        a->releases++;
    } else if (a->id_keyboard && obj == a->id_keyboard && op == 3) {             /* key */
        NEED(24);
        a->keys++;
        if (a->setup_done && a->cfg.key && a->cfg.key(a->cfg.user, rd32(msg + 16), rd32(msg + 20) ? 1 : 0))
            a->dirty = 1;
    }
    /* Everything else (wl_shm.format, keyboard keymap/enter/leave/modifiers/
     * repeat_info, seat name, ...) is ignored; fds they carry are closed in pump(). */
#undef SEND_OR_FAIL
#undef NEED
}

/* One poll and at most one recvmsg; dispatches the complete events received.
 * Returns -1 when the loop must end with an error (status already set). */
static int pump(struct auwl *a, int timeout_ms)
{
    while (a->running) {
        size_t off = 0;
        while (a->running && a->rxhave - off >= 8) {
            uint32_t obj = rd32(a->rx + off);
            uint32_t word = rd32(a->rx + off + 4);
            uint32_t size = word >> 16, op = word & 0xffff;
            if (size < 8 || size > sizeof a->rx || (size & 3)) {
                fail(a, AUWL_E_PROTOCOL, "invalid event size %u (object=%u opcode=%u)", size, obj, op);
                return -1;
            }
            if (off + size > a->rxhave)
                break;
            handle_event(a, a->rx + off, size, obj, op);
            off += size;
        }
        if (a->failed) return -1;
        if (off) {
            memmove(a->rx, a->rx + off, a->rxhave - off);
            a->rxhave -= off;
            return 0; /* one batch per iteration keeps drawing and timers responsive */
        }
        if (!a->running) return 0;
        struct pollfd p = { .fd = a->fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&p, 1, timeout_ms);
        if (pr < 0 && errno != EINTR) { fail(a, AUWL_E_CLOSED, "poll: %s", strerror(errno)); return -1; }
        if (pr <= 0 || !p.revents) return 0;
        struct iovec iov = { .iov_base = a->rx + a->rxhave, .iov_len = sizeof a->rx - a->rxhave };
        union {
            char buf[CMSG_SPACE(64 * sizeof(int))];
            struct cmsghdr align;
        } u;
        struct msghdr mh;
        memset(&mh, 0, sizeof mh);
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = u.buf;
        mh.msg_controllen = sizeof u.buf;
        ssize_t n = recvmsg(a->fd, &mh, MSG_CMSG_CLOEXEC);
        if (n == 0) { fail(a, AUWL_E_CLOSED, "compositor closed the connection"); return -1; }
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) return 0;
            fail(a, AUWL_E_CLOSED, "recvmsg: %s", strerror(errno));
            return -1;
        }
        /* No event used here takes an fd (keymap fds are not needed): close all. */
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                for (size_t i = 0; i < count; i++) {
                    int got;
                    memcpy(&got, CMSG_DATA(c) + i * sizeof(int), sizeof(int));
                    close(got);
                }
            }
        }
        a->rxhave += (size_t)n;
        /* rxhave cannot reach sizeof rx without a complete event: sizes above it are rejected. */
    }
    return 0;
}

static int roundtrip(struct auwl *a)
{
    if (send_sync(a)) return fail(a, AUWL_E_SETUP, "sync send failed");
    long end = now_ms() + SETUP_WAIT_MS;
    while (a->cb_pending && a->running && now_ms() < end)
        if (pump(a, 100) < 0) return a->status;
    if (a->failed) return a->status;
    if (!a->running) return fail(a, AUWL_E_SETUP, "closed during setup");
    if (a->cb_pending) return fail(a, AUWL_E_SETUP, "compositor did not answer wl_display.sync within %d ms", SETUP_WAIT_MS);
    return 0;
}

/* ------------------------------------------------------------------- setup */

static int valid_str(const char *s)
{
    if (!s || !*s || strlen(s) > AUWL_MAX_STR) return 0;
    for (; *s; s++) if ((unsigned char)*s < 32) return 0;
    return 1;
}

int auwl_init(struct auwl *a, const struct auwl_config *cfg)
{
    memset(a, 0, sizeof *a);
    a->fd = -1;
    a->shm_fd = -1;
    a->next_id = 2;
    a->running = 1;
    if (!cfg) return fail(a, AUWL_E_ARGS, "no config");
    a->cfg = *cfg;
    if (cfg->width < 1 || cfg->height < 1 || cfg->width > AUWL_MAX_DIM || cfg->height > AUWL_MAX_DIM)
        return fail(a, AUWL_E_ARGS, "size %dx%d outside 1..%d", cfg->width, cfg->height, AUWL_MAX_DIM);
    if (!valid_str(cfg->title) || !valid_str(cfg->app_id))
        return fail(a, AUWL_E_ARGS, "title and app_id must be 1..%d printable bytes", AUWL_MAX_STR);
    if (cfg->shell != AUWL_SHELL_AUTO && cfg->shell != AUWL_SHELL_XDG && cfg->shell != AUWL_SHELL_LEGACY)
        return fail(a, AUWL_E_ARGS, "invalid shell choice");
    if (!cfg->draw) return fail(a, AUWL_E_ARGS, "draw callback required");
    if (cfg->max_seconds < 0 || cfg->idle_ms < 0 || cfg->idle_ms > 10000)
        return fail(a, AUWL_E_ARGS, "max_seconds >= 0 and idle_ms 0..10000 required");
    if (!a->cfg.idle_ms) a->cfg.idle_ms = 200;
    a->buf_size = (size_t)cfg->width * 4u * (size_t)cfg->height;
    a->pool_size = a->buf_size * AUWL_BUFFERS;
    if (a->pool_size > 0x7fffffffu) return fail(a, AUWL_E_ARGS, "pool too large");

    char path[108];
    if (cfg->socket_path) {
        if (strlen(cfg->socket_path) >= sizeof path) return fail(a, AUWL_E_ARGS, "socket path too long");
        snprintf(path, sizeof path, "%s", cfg->socket_path);
    } else {
        const char *runtime = getenv("XDG_RUNTIME_DIR"), *display = getenv("WAYLAND_DISPLAY");
        if (!display || !*display) display = "wayland-0";
        int n = *display == '/' ? snprintf(path, sizeof path, "%s", display)
                                : snprintf(path, sizeof path, "%s/%s", runtime && *runtime ? runtime : "/run", display);
        if (n < 0 || (size_t)n >= sizeof path) return fail(a, AUWL_E_ARGS, "socket path too long");
    }

    struct sockaddr_un sa;
    a->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (a->fd < 0) return fail(a, AUWL_E_CONNECT, "socket: %s", strerror(errno));
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, path, strlen(path));
    if (connect(a->fd, (struct sockaddr *)&sa, sizeof sa) < 0)
        return fail(a, AUWL_E_CONNECT, "connect %s: %s", path, strerror(errno));

    struct msg m;
#define SEND(mm, f) do { if (m_send(a, (mm), (f))) return fail(a, AUWL_E_SETUP, "send failed during setup"); } while (0)
    a->id_registry = a->next_id++;
    m_init(&m, 1, 1);
    m_word(&m, a->id_registry);
    SEND(&m, -1);
    if (roundtrip(a)) return a->status;

    a->using_xdg = cfg->shell != AUWL_SHELL_LEGACY && a->name_xdg_wm;
    if (cfg->shell == AUWL_SHELL_XDG && !a->name_xdg_wm)
        return fail(a, AUWL_E_MISSING_GLOBAL, "xdg_wm_base not advertised");
    if (!a->name_compositor) return fail(a, AUWL_E_MISSING_GLOBAL, "wl_compositor not advertised");
    if (!a->name_shm) return fail(a, AUWL_E_MISSING_GLOBAL, "wl_shm not advertised");
    if (!a->using_xdg && !a->name_shell)
        return fail(a, AUWL_E_MISSING_GLOBAL, cfg->shell == AUWL_SHELL_LEGACY ? "wl_shell not advertised"
                                                                          : "neither xdg_wm_base nor wl_shell advertised");
#define BIND(global, iface, ver, newid) do { \
        m_init(&m, a->id_registry, 0); m_word(&m, (global)); m_str(&m, (iface)); \
        m_word(&m, (ver)); m_word(&m, (newid)); SEND(&m, -1); } while (0)
    a->id_compositor = a->next_id++;
    BIND(a->name_compositor, "wl_compositor", a->ver_compositor < 4 ? a->ver_compositor : 4, a->id_compositor);
    a->id_shm = a->next_id++;
    BIND(a->name_shm, "wl_shm", 1, a->id_shm);
    if (a->using_xdg) { a->id_xdg_wm = a->next_id++; BIND(a->name_xdg_wm, "xdg_wm_base", 1, a->id_xdg_wm); }
    else { a->id_shell = a->next_id++; BIND(a->name_shell, "wl_shell", 1, a->id_shell); }
    if (a->name_seat) { a->id_seat = a->next_id++; BIND(a->name_seat, "wl_seat", a->ver_seat < 4 ? a->ver_seat : 4, a->id_seat); }
    if (cfg->use_tizen_policy && a->name_policy) { a->id_policy = a->next_id++; BIND(a->name_policy, "tizen_policy", 7, a->id_policy); }
#undef BIND
    if (roundtrip(a)) return a->status;
    if ((a->seat_caps & 2) && request_keyboard(a)) return fail(a, AUWL_E_SETUP, "get_keyboard send failed");

    a->id_surface = a->next_id++;
    m_init(&m, a->id_compositor, 0);
    m_word(&m, a->id_surface);
    SEND(&m, -1);
    if (a->using_xdg) {
        a->id_xdg_surface = a->next_id++;
        m_init(&m, a->id_xdg_wm, 2); m_word(&m, a->id_xdg_surface); m_word(&m, a->id_surface); SEND(&m, -1);
        a->id_xdg_toplevel = a->next_id++;
        m_init(&m, a->id_xdg_surface, 1); m_word(&m, a->id_xdg_toplevel); SEND(&m, -1);
        m_init(&m, a->id_xdg_toplevel, 2); m_str(&m, cfg->title); SEND(&m, -1);
        m_init(&m, a->id_xdg_toplevel, 3); m_str(&m, cfg->app_id); SEND(&m, -1);
        if (!cfg->windowed) { m_init(&m, a->id_xdg_toplevel, 11); m_word(&m, 0); SEND(&m, -1); }
        /* The first commit is deliberately empty; configure is acknowledged before any attach. */
        m_init(&m, a->id_surface, 6); SEND(&m, -1);
    } else {
        a->id_shell_surface = a->next_id++;
        m_init(&m, a->id_shell, 0); m_word(&m, a->id_shell_surface); m_word(&m, a->id_surface); SEND(&m, -1);
        m_init(&m, a->id_shell_surface, 8); m_str(&m, cfg->title); SEND(&m, -1);
        if (cfg->windowed) m_init(&m, a->id_shell_surface, 3);
        else { m_init(&m, a->id_shell_surface, 5); m_word(&m, 0); m_word(&m, 0); m_word(&m, 0); }
        SEND(&m, -1);
    }
    if (a->id_policy) {
        m_init(&m, a->id_policy, 39); m_word(&m, (uint32_t)getpid()); m_str(&m, cfg->app_id); SEND(&m, -1); /* set_appid */
        m_init(&m, a->id_policy, 10); m_word(&m, a->id_surface); m_word(&m, cfg->windowed ? 0 : 2); SEND(&m, -1); /* set_type */
        m_init(&m, a->id_policy, 2); m_word(&m, a->id_surface); SEND(&m, -1); /* activate */
    }
    if (roundtrip(a)) return a->status;
    if (a->using_xdg) {
        long end = now_ms() + SETUP_WAIT_MS;
        while (a->running && !a->xdg_configured && now_ms() < end)
            if (pump(a, 50) < 0) return a->status;
        if (a->failed) return a->status;
        if (!a->running) return fail(a, AUWL_E_CONFIGURE, "closed before the first configure");
        if (!a->xdg_configured) return fail(a, AUWL_E_CONFIGURE, "no xdg_surface.configure within %d ms", SETUP_WAIT_MS);
    }

    a->shm_fd = (int)syscall(SYS_memfd_create, "auwl", 1 /* MFD_CLOEXEC */);
    if (a->shm_fd < 0) return fail(a, AUWL_E_SHM, "memfd_create: %s", strerror(errno));
    if (ftruncate(a->shm_fd, (off_t)a->pool_size) < 0) return fail(a, AUWL_E_SHM, "ftruncate: %s", strerror(errno));
    void *px = mmap(NULL, a->pool_size, PROT_READ | PROT_WRITE, MAP_SHARED, a->shm_fd, 0);
    if (px == MAP_FAILED) return fail(a, AUWL_E_SHM, "mmap: %s", strerror(errno));
    a->pool = px;
    a->id_pool = a->next_id++;
    m_init(&m, a->id_shm, 0);
    m_word(&m, a->id_pool);
    m_word(&m, (uint32_t)a->pool_size);   /* the fd travels only as SCM_RIGHTS */
    SEND(&m, a->shm_fd);
    for (int slot = 0; slot < AUWL_BUFFERS; slot++) {
        a->id_buffers[slot] = a->next_id++;
        m_init(&m, a->id_pool, 0); m_word(&m, a->id_buffers[slot]);
        m_word(&m, (uint32_t)(slot * a->buf_size)); m_word(&m, (uint32_t)cfg->width); m_word(&m, (uint32_t)cfg->height);
        m_word(&m, (uint32_t)cfg->width * 4u); m_word(&m, 0); /* ARGB8888, drawn opaque */
        SEND(&m, -1);
    }
#undef SEND
    a->setup_done = 1;
    a->dirty = 1;
    a->status = AUWL_OK;
    return AUWL_OK;
}

/* -------------------------------------------------------------------- loop */

static int commit(struct auwl *a, int slot)
{
    struct msg m;
    m_init(&m, a->id_surface, 1); m_word(&m, a->id_buffers[slot]); m_word(&m, 0); m_word(&m, 0);
    if (m_send(a, &m, -1)) return -1;
    m_init(&m, a->id_surface, 2); m_word(&m, 0); m_word(&m, 0);
    m_word(&m, (uint32_t)a->cfg.width); m_word(&m, (uint32_t)a->cfg.height);
    if (m_send(a, &m, -1)) return -1;
    m_init(&m, a->id_surface, 6);
    return m_send(a, &m, -1);
}

int auwl_run(struct auwl *a)
{
    if (!a->setup_done || a->failed) return a->failed ? a->status : fail(a, AUWL_E_ARGS, "auwl_run before successful auwl_init");
    long start = now_ms();
    while (a->running) {
        if (a->cfg.stop_flag && *a->cfg.stop_flag) { a->stop_reason = AUWL_STOP_SIGNAL; break; }
        if (a->cfg.max_seconds && now_ms() - start >= (long)a->cfg.max_seconds * 1000L) {
            a->stop_reason = AUWL_STOP_DEADLINE;
            break;
        }
        if (a->cfg.tick && a->cfg.tick(a->cfg.user)) a->dirty = 1;
        if (!a->running) break;
        if (a->dirty && (!a->using_xdg || a->xdg_configured)) {
            int slot = !a->buffer_busy[0] ? 0 : !a->buffer_busy[1] ? 1 : -1;
            if (slot >= 0) {   /* otherwise wait for wl_buffer.release; never draw into a held buffer */
                struct auwl_fb fb = { (uint32_t *)((unsigned char *)a->pool + (size_t)slot * a->buf_size),
                                      a->cfg.width, a->cfg.height, a->cfg.width };
                a->cfg.draw(a->cfg.user, &fb);
                if (commit(a, slot)) { fail(a, AUWL_E_SEND, "commit send failed"); break; }
                a->buffer_busy[slot] = 1;
                a->frames++;
                a->dirty = 0;
                if (!a->mapped) {
                    a->mapped = 1;
                    if (a->id_policy) {   /* re-activate after the first frame, as the prototype does */
                        struct msg m;
                        m_init(&m, a->id_policy, 2); m_word(&m, a->id_surface);
                        if (m_send(a, &m, -1)) { fail(a, AUWL_E_SEND, "activate send failed"); break; }
                    }
                }
            }
        }
        if (pump(a, a->cfg.idle_ms) < 0) break;
    }
    if (a->failed) return a->status;
    if (a->stop_reason == AUWL_STOP_NONE) a->stop_reason = AUWL_STOP_APP;
    return AUWL_OK;
}

void auwl_redraw(struct auwl *a) { a->dirty = 1; }

void auwl_quit(struct auwl *a)
{
    if (a->running && a->stop_reason == AUWL_STOP_NONE) a->stop_reason = AUWL_STOP_APP;
    a->running = 0;
}

void auwl_destroy(struct auwl *a)
{
    if (a->pool) { munmap(a->pool, a->pool_size); a->pool = NULL; }
    if (a->shm_fd >= 0) { close(a->shm_fd); a->shm_fd = -1; }
    if (a->fd >= 0) { close(a->fd); a->fd = -1; }
    a->running = 0;
}

const char *auwl_status_name(int s)
{
    switch (s) {
    case AUWL_OK: return "ok";
    case AUWL_E_PROTOCOL: return "protocol-error";
    case AUWL_E_ARGS: return "bad-arguments";
    case AUWL_E_CONNECT: return "connect-failed";
    case AUWL_E_MISSING_GLOBAL: return "missing-global";
    case AUWL_E_SETUP: return "setup-failed";
    case AUWL_E_CONFIGURE: return "configure-failed";
    case AUWL_E_SHM: return "shm-failed";
    case AUWL_E_CLOSED: return "compositor-closed";
    case AUWL_E_SEND: return "send-failed";
    default: return "unknown";
    }
}

const char *auwl_stop_name(enum auwl_stop r)
{
    switch (r) {
    case AUWL_STOP_NONE: return "none";
    case AUWL_STOP_APP: return "app";
    case AUWL_STOP_CLOSE: return "toplevel-close";
    case AUWL_STOP_SIGNAL: return "signal";
    case AUWL_STOP_DEADLINE: return "deadline";
    case AUWL_STOP_ERROR: return "error";
    }
    return "unknown";
}
