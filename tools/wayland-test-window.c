/*
 * Fullscreen Wayland test client for the AU8000.
 *
 * Creates a fullscreen wl_shell surface, fills a shm buffer with a colored
 * test pattern and a moving bar, commits frames for a fixed duration, and
 * prints any keyboard events received from the remote. Exits on its own;
 * nothing is installed and no Tizen state is changed.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <poll.h>

#ifndef SYS_memfd_create
#define SYS_memfd_create 385
#endif

#define WIDTH  1920
#define HEIGHT 1080
#define STRIDE (WIDTH * 4)
#define SHM_SIZE ((size_t)STRIDE * HEIGHT)

static int fd;
static uint32_t next_id = 2;

static uint32_t id_registry, id_cb;
static uint32_t name_compositor, name_shm, name_shell, name_seat;
static uint32_t id_compositor, id_shm, id_shell, id_seat;
static uint32_t id_surface, id_shell_surface, id_pool, id_buffer, id_keyboard;
static int cb_pending, running = 1;
static int frames, keys_seen;
static unsigned char rxbuf[16384];
static size_t rxhave;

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
    uint32_t n = (uint32_t)strlen(s) + 1;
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

static int m_send(struct msg *m, int send_fd)
{
    uint32_t word = ((uint32_t)m->o << 16) | m->op;
    memcpy(m->b + 4, &word, 4);

    if (send_fd < 0) {
        size_t sent = 0;
        while (sent < m->o) {
            ssize_t n = send(fd, m->b + sent, m->o - sent, 0);
            if (n <= 0)
                return -1;
            sent += (size_t)n;
        }
        return 0;
    }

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
    return sendmsg(fd, &mh, 0) < 0 ? -1 : 0;
}

static int send_sync(void)
{
    id_cb = next_id++;
    struct msg m;
    m_init(&m, 1, 0);
    m_word(&m, id_cb);
    cb_pending = 1;
    return m_send(&m, -1);
}

static uint32_t rd32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void handle_event(const unsigned char *msg, uint32_t size, uint32_t obj, uint32_t op)
{
    if (obj == 1 && op == 0) {
        printf("DISPLAY ERROR\n");
        running = 0;
        return;
    }
    if (obj == id_registry && op == 0 && size >= 20) {
        uint32_t name = rd32(msg + 8);
        uint32_t slen = rd32(msg + 12);
        uint32_t padded = (slen + 3) & ~3u;
        if (16 + padded + 4 > size)
            return;
        char iface[128];
        uint32_t copy = slen < sizeof iface ? slen : sizeof iface - 1;
        memcpy(iface, msg + 16, copy);
        iface[copy] = 0;
        if (!strcmp(iface, "wl_compositor")) name_compositor = name;
        else if (!strcmp(iface, "wl_shm")) name_shm = name;
        else if (!strcmp(iface, "wl_shell")) name_shell = name;
        else if (!strcmp(iface, "wl_seat")) name_seat = name;
    } else if (obj == id_cb && op == 0) {
        cb_pending = 0;
    } else if (id_shell_surface && obj == id_shell_surface && op == 0) {
        uint32_t serial = rd32(msg + 8);
        struct msg m;
        m_init(&m, id_shell_surface, 0);
        m_word(&m, serial);
        m_send(&m, -1);
    } else if (id_keyboard && obj == id_keyboard && op == 3 && size >= 24) {
        uint32_t key = rd32(msg + 16);
        uint32_t state = rd32(msg + 20);
        printf("KEY code=%u state=%s\n", key, state ? "pressed" : "released");
        fflush(stdout);
        keys_seen++;
    }
}

static int pump(int timeout_ms)
{
    while (running) {
        size_t off = 0;
        while (rxhave - off >= 8) {
            uint32_t obj = rd32(rxbuf + off);
            uint32_t word = rd32(rxbuf + off + 4);
            uint32_t size = word >> 16, op = word & 0xffff;
            if (size < 8 || size > sizeof rxbuf)
                return -1;
            if (off + size > rxhave)
                break;
            handle_event(rxbuf + off, size, obj, op);
            off += size;
        }
        if (off) {
            memmove(rxbuf, rxbuf + off, rxhave - off);
            rxhave -= off;
        }
        if (rxhave == sizeof rxbuf)
            return -1;

        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, timeout_ms) <= 0)
            return 0;

        struct iovec iov = { .iov_base = rxbuf + rxhave, .iov_len = sizeof rxbuf - rxhave };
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
        ssize_t n = recvmsg(fd, &mh, MSG_CMSG_CLOEXEC);
        if (n <= 0)
            return (int)n;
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
        rxhave += (size_t)n;
    }
    return 0;
}

static int roundtrip(void)
{
    if (send_sync())
        return -1;
    int guard = 200;
    while (cb_pending && running && guard-- > 0) {
        if (pump(100) < 0)
            return -1;
    }
    return cb_pending ? -1 : 0;
}

static void fill_pattern(uint32_t *px, int frame)
{
    static const uint32_t bars[4] = { 0x00ff0000, 0x0000ff00, 0x000000ff, 0x00ffffff };
    int band = HEIGHT / 4;
    for (int y = 0; y < HEIGHT; y++) {
        uint32_t base = bars[y / band];
        uint32_t *row = px + (size_t)y * WIDTH;
        for (int x = 0; x < WIDTH; x++)
            row[x] = base;
    }
    int barx = (frame * 64) % (WIDTH - 160);
    for (int y = 0; y < HEIGHT; y++) {
        uint32_t *row = px + (size_t)y * WIDTH;
        for (int x = barx; x < barx + 160; x++)
            row[x] = 0x00000000;
    }
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/run/wayland-0";
    int seconds = argc > 2 ? atoi(argv[2]) : 12;
    if (seconds <= 0)
        seconds = 12;

    struct sockaddr_un sa;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) { perror("connect"); return 2; }

    struct msg m;
    id_registry = next_id++;
    m_init(&m, 1, 1);
    m_word(&m, id_registry);
    if (m_send(&m, -1) || roundtrip()) { printf("registry roundtrip failed\n"); return 3; }
    printf("globals compositor=%u shm=%u shell=%u seat=%u\n",
           name_compositor, name_shm, name_shell, name_seat);
    if (!name_compositor || !name_shm || !name_shell || !name_seat) {
        printf("missing required globals\n");
        return 4;
    }

    id_compositor = next_id++;
    id_shm = next_id++;
    id_shell = next_id++;
    id_seat = next_id++;

#define BIND(global, iface, ver, newid) do { \
        m_init(&m, id_registry, 0); \
        m_word(&m, (global)); \
        m_str(&m, (iface)); \
        m_word(&m, (ver)); \
        m_word(&m, (newid)); \
        if (m_send(&m, -1)) return 5; \
    } while (0)

    BIND(name_compositor, "wl_compositor", 4, id_compositor);
    BIND(name_shm, "wl_shm", 1, id_shm);
    BIND(name_shell, "wl_shell", 1, id_shell);
    BIND(name_seat, "wl_seat", 4, id_seat);

    id_keyboard = next_id++;
    m_init(&m, id_seat, 1);
    m_word(&m, id_keyboard);
    if (m_send(&m, -1)) return 5;

    id_surface = next_id++;
    m_init(&m, id_compositor, 0);
    m_word(&m, id_surface);
    if (m_send(&m, -1)) return 5;

    id_shell_surface = next_id++;
    m_init(&m, id_shell, 0);
    m_word(&m, id_shell_surface);
    m_word(&m, id_surface);
    if (m_send(&m, -1)) return 5;

    m_init(&m, id_shell_surface, 8);
    m_str(&m, "AU8000 test");
    if (m_send(&m, -1)) return 5;

    m_init(&m, id_shell_surface, 5);
    m_word(&m, 0);
    m_word(&m, 0);
    m_word(&m, 0);
    if (m_send(&m, -1)) return 5;

    if (roundtrip()) { printf("setup roundtrip failed\n"); return 6; }

    int shm_fd = (int)syscall(SYS_memfd_create, "au8000-test", 1);
    if (shm_fd < 0) { perror("memfd"); return 7; }
    if (ftruncate(shm_fd, (off_t)SHM_SIZE) < 0) { perror("ftruncate"); return 7; }
    uint32_t *px = mmap(NULL, SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (px == MAP_FAILED) { perror("mmap"); return 7; }

    id_pool = next_id++;
    m_init(&m, id_shm, 0);
    m_word(&m, id_pool);
    m_word(&m, (uint32_t)SHM_SIZE);
    m_word(&m, 0); /* fd placeholder, carried by SCM_RIGHTS */
    if (m_send(&m, shm_fd)) return 8;

    id_buffer = next_id++;
    m_init(&m, id_pool, 0);
    m_word(&m, id_buffer);
    m_word(&m, 0);
    m_word(&m, WIDTH);
    m_word(&m, HEIGHT);
    m_word(&m, STRIDE);
    m_word(&m, 1);
    if (m_send(&m, -1)) return 8;

    fill_pattern(px, 0);
    m_init(&m, id_surface, 1);
    m_word(&m, id_buffer);
    m_word(&m, 0);
    m_word(&m, 0);
    if (m_send(&m, -1)) return 9;
    m_init(&m, id_surface, 2);
    m_word(&m, 0); m_word(&m, 0); m_word(&m, WIDTH); m_word(&m, HEIGHT);
    if (m_send(&m, -1)) return 9;
    m_init(&m, id_surface, 6);
    if (m_send(&m, -1)) return 9;
    printf("fullscreen frame committed\n");
    fflush(stdout);

    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int frame = 0;
    while (running) {
        pump(400);
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec - start.tv_sec >= seconds)
            break;
        frame++;
        fill_pattern(px, frame);
        m_init(&m, id_surface, 2);
        m_word(&m, 0); m_word(&m, 0); m_word(&m, WIDTH); m_word(&m, HEIGHT);
        m_send(&m, -1);
        m_init(&m, id_surface, 6);
        m_send(&m, -1);
        frames++;
    }

    printf("RESULT frames=%d keys=%d\n", frames, keys_seen);
    close(fd);
    return 0;
}
