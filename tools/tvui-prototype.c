/*
 * AU8000 custom TV interface prototype: clock + tiles.
 *
 * Fullscreen Wayland client, statically linked, launched through elf-run.dll.
 * Draws a 12-hour clock, date, and four tiles with arrow-key focus and Enter
 * selection. Back / Home / Power exit back to Tizen. A safety timer exits
 * after five minutes so the prototype cannot strand the TV.
 *
 * Font: font8x8_basic (public domain), see tools/font8x8_basic.h.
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
#include <signal.h>

/* Optional local control socket (--control PATH); see tools/app-control/. */
#define PUMP_EXTRA_FDS 8
static int appctl_poll_fds(struct pollfd *p, int max);
static volatile sig_atomic_t stop_requested;
static void request_stop(int sig) { (void)sig; stop_requested = 1; }

#include "font8x8_basic.h"
#include "platform-port/tvui-evdev.c"

#ifndef SYS_memfd_create
#define SYS_memfd_create 385
#endif

#define WIDTH  1920
#define HEIGHT 1080
#define STRIDE (WIDTH * 4)
#define SHM_SIZE ((size_t)STRIDE * HEIGHT)
#define BUFFER_COUNT 2
#define POOL_SIZE (SHM_SIZE * BUFFER_COUNT)

#define C_BG         0xFF101418u
#define C_PANEL      0xFF1E2833u
#define C_PANEL_EDGE 0xFF304052u
#define C_FOCUS      0xFFF5A623u
#define C_TEXT       0xFFE6EDF3u
#define C_DIM        0xFF8B949Eu
#define C_ON_FOCUS   0xFF101418u
#define C_WHITE      0xFFFFFFFFu

#define N_TILES 4
static const char *tile_labels[N_TILES] = { "CONSOLE", "NETWORK", "SYSTEM", "APPS" };

/* ---------------------------------------------------------------- Wayland */

static int fd;
static uint32_t next_id = 2;
static uint32_t id_registry, id_cb;
static uint32_t name_compositor, name_shm, name_shell, name_seat, name_policy;
static uint32_t id_compositor, id_shm, id_shell, id_seat, id_policy;
static uint32_t id_surface, id_shell_surface, id_pool, id_keyboard;
/* XKB keycodes from the installed TV map; evdev/Wayland events are minus 8. */
static uint32_t name_keyrouter, id_keyrouter;
static const uint32_t shortcut_xkb[4] = {234, 229, 568, 224};
static int block_app_shortcuts;
static int mic_input_enabled, mic_pressed;
static uint64_t mic_pressed_at;
static unsigned shortcut_grab_mask, shortcut_reply_mask, shortcut_events;
static uint32_t name_xdg_wm, id_xdg_wm, id_xdg_surface, id_xdg_toplevel;
static uint32_t ver_compositor, ver_seat;  /* advertised; never bind above them */
static uint32_t id_buffers[BUFFER_COUNT], seat_caps;
static int buffer_busy[BUFFER_COUNT], using_xdg, xdg_configured;
static unsigned frames_committed, buffer_releases;
static int cb_pending, running = 1, protocol_failed;
static unsigned char rxbuf[16384];
static size_t rxhave;

static int dirty = 1;
static int focus, selected = -1;
static int panel;
static pid_t gui_child;
static char gui_app_id[41];
static int gui_have_status, gui_last_status;
static uint32_t key_dispatch_code, gui_trigger_key;
static uint64_t gui_trigger_until; /* bounded launch-mirror guard after startup failure */
static int gui_start(const char *command,const char *id,const char *label);
static int gui_tick(void);
static void gui_cleanup(void);
static void direct_yield_to_gui(void);
/* Wayland keyboard focus as last reported by enter/leave. Assumed held until a
 * leave arrives, so compositors without focus events keep the old behaviour. */
static int kbd_focus = 1;
static unsigned direct_keys_unfocused;
static void gui_cancel(void);
static int overview_key(uint32_t key, uint32_t state);
static struct timespec sel_at;
static int last_minute = -1;

/* Optional settings (--config PATH); see tools/app-settings/SCHEMA.md.
 * Without --config every value equals the previous hardcoded behavior. */
#define AU8_SETTINGS_IMPL
#include "app-settings/settings.h"
static int clock_24h;                       /* settings: clock = 24h */
static const char *files_start_dir = "/";   /* settings: files_start_dir */
static int max_seconds_cli;                 /* --max-seconds given explicitly */

/* Terminal workstream hooks; implemented in tvui-terminal.h. */
static int term_is_active(void);
static int terminal_key(uint32_t key, uint32_t state);
static int terminal_tick(void);
static void terminal_enter(void);
static void terminal_leave(void);
static void terminal_render(uint32_t *fb);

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
            ssize_t n = send(fd, m->b + sent, m->o - sent, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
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
    ssize_t n;
    do { n = sendmsg(fd, &mh, MSG_NOSIGNAL); } while (n < 0 && errno == EINTR);
    if (n <= 0) return -1;
    /* SCM_RIGHTS is delivered with the first bytes; finish a short write
     * without resending the descriptor. */
    size_t sent = (size_t)n;
    while (sent < m->o) {
        n = send(fd, m->b + sent, m->o - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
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

static void route_key(uint32_t key, uint32_t state)
{
    if (panel == 1 && term_is_active()) { terminal_key(key, state); return; }
    if (panel == 1 && !term_is_active() && state && key == 60) { terminal_enter(); return; }
    if (overview_key(key, state)) return;
    if (!state) return;
    switch (key) {
        case 105: focus = (focus + N_TILES - 1) % N_TILES; dirty = 1; break;
        case 106: focus = (focus + 1) % N_TILES; dirty = 1; break;
        case 28:
        case 96:
            panel = focus + 1;
            dirty = 1;
            clock_gettime(CLOCK_MONOTONIC, &sel_at);
            dirty = 1;
            break;
        case 174: /* Exit on some TV remotes */
        case 172: /* Home page on some TV remotes */
        case 158: /* Back */
        case 102: /* Home */
        case 116: /* Power */
        case 1:   /* Esc */
            running = 0;
            break;
        default:
            break;
    }
}

/* Keep input owned by the foreground app, including queued launch-key
 * mirrors before its window maps or when startup fails immediately. */
static void on_key(uint32_t key,uint32_t state)
{
    if (mic_input_enabled && key==216) {
        struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
        mic_pressed=!!state; mic_pressed_at=(uint64_t)t.tv_sec*1000u+(uint64_t)t.tv_nsec/1000000u;
        dirty=1; return;
    }
    if (block_app_shortcuts) for (unsigned i=0;i<3;i++) if (key+8==shortcut_xkb[i]) {
        if (state==1) { shortcut_events++; printf("SHORTCUT_IGNORED key=%u\n",key); fflush(stdout); }
        return;
    }
    if(gui_trigger_key && gui_trigger_until) {
        struct timespec now;clock_gettime(CLOCK_MONOTONIC,&now);
        uint64_t ms=(uint64_t)now.tv_sec*1000u+(uint64_t)now.tv_nsec/1000000u;
        if(ms>=gui_trigger_until) {gui_trigger_key=0;gui_trigger_until=0;}
    }
    if(gui_trigger_key && key==gui_trigger_key) {
        if(!state) gui_trigger_key=0;
        return;
    }
    if(gui_child) {
        if(state && (key==102 || key==172 || key==116)) running=0;
        /* The launcher only receives keys while it holds focus, so the app has
         * not taken input (still starting, or never focused): Back cancels it. */
        else if(state && (key==158 || key==174 || key==1)) gui_cancel();
        return;
    }
    key_dispatch_code=state ? key : 0;
    route_key(key,state);
    key_dispatch_code=0;
}

/* Direct input is explicitly opt-in and never grabs devices. */
static int direct_input, direct_active, direct_polling;
static unsigned direct_key_events, wayland_keys_ignored;
static int direct_gui_handoff;
static char direct_path[64];
static struct tvui_evdev_set input_set;
static void direct_input_tick(void);
static void direct_discard_queued(void);
static void direct_reset_keys(void);
static void on_evdev(void *ctx, const struct tvui_evdev_event *ev)
{
    (void)ctx;
    if (!direct_active) return;
    if (ev->type==TVUI_EV_SYN && ev->code==3) direct_reset_keys();
    if (ev->type==TVUI_EV_KEY && !ev->orphan && !kbd_focus) {
        /* Another surface owns keyboard input (e.g. an app not started by this
         * launcher): the raw reader must not drive the background launcher. */
        direct_keys_unfocused++;
        return;
    }
    if (ev->type==TVUI_EV_KEY && !ev->orphan) {
        direct_key_events++;
        on_key(ev->code,ev->value ? 1 : 0);
    }
}

static void handle_event(const unsigned char *msg, uint32_t size, uint32_t obj, uint32_t op)
{
    /* An event shorter than its arguments is a protocol error, not something to skip. */
#define NEED(n) do { if (size < (n)) { \
        fprintf(stderr, "truncated event object=%u opcode=%u size=%u\n", obj, op, size); \
        protocol_failed = 1; running = 0; return; } } while (0)
    if (obj == 1 && op == 0) {
        if (size >= 20) {
            uint32_t n = rd32(msg + 16);
            if (n && n <= size - 20)
                printf("DISPLAY ERROR object=%u code=%u message=%.*s\n",
                       rd32(msg + 8), rd32(msg + 12), (int)n, (const char *)msg + 20);
        }
        fflush(stdout);
        protocol_failed = 1; running = 0;
    } else if (obj == id_registry && op == 0) {
        NEED(20);
        uint32_t name = rd32(msg + 8);
        uint32_t slen = rd32(msg + 12);
        /* Bound before rounding or indexing: slen is a wire value. */
        if (!slen || slen > size - 20 || msg[16 + slen - 1] != 0) {
            fprintf(stderr, "invalid registry interface string\n");
            protocol_failed = 1; running = 0; return;
        }
        uint32_t padded = (slen + 3) & ~3u;
        NEED(16 + padded + 4);
        char iface[128];
        uint32_t copy = slen < sizeof iface ? slen : sizeof iface - 1;
        memcpy(iface, msg + 16, copy);
        iface[copy] = 0;
        uint32_t version = rd32(msg + 16 + padded);
        if (!strcmp(iface, "wl_compositor")) { name_compositor = name; ver_compositor = version; }
        else if (!strcmp(iface, "wl_shm")) name_shm = name;
        else if (!strcmp(iface, "wl_shell")) name_shell = name;
        else if (!strcmp(iface, "xdg_wm_base")) name_xdg_wm = name;
        else if (!strcmp(iface, "wl_seat")) { name_seat = name; ver_seat = version; }
        else if (!strcmp(iface, "tizen_keyrouter") && version >= 1) name_keyrouter = name;
        else if (!strcmp(iface, "tizen_policy") && version >= 7) name_policy = name; /* opcode 39 needs v7 */
    } else if (id_keyrouter && obj == id_keyrouter && op == 0) {
        NEED(24);
        uint32_t surface=rd32(msg+8), key=rd32(msg+12), mode=rd32(msg+16), error=rd32(msg+20);
        for (unsigned i=0;i<4;i++) if (surface==id_surface && key==shortcut_xkb[i]) {
            shortcut_reply_mask |= 1u<<i;
            if (!error && mode==4) shortcut_grab_mask |= 1u<<i;
            else shortcut_grab_mask &= ~(1u<<i);
            printf("SHORTCUT_GRAB key=%u mode=%u error=%u accepted=%u\n",key,mode,error,!!(shortcut_grab_mask&(1u<<i)));
            fflush(stdout);
        }
    } else if (obj == id_cb && op == 0) {
        cb_pending = 0;
    } else if (id_shell_surface && obj == id_shell_surface && op == 0) {
        NEED(12);
        struct msg m;
        m_init(&m, id_shell_surface, 0);
        m_word(&m, rd32(msg + 8));
        m_send(&m, -1);
    } else if (id_xdg_wm && obj == id_xdg_wm && op == 0) {
        NEED(12);
        struct msg m; m_init(&m, id_xdg_wm, 3); m_word(&m, rd32(msg + 8)); m_send(&m, -1);
    } else if (id_xdg_surface && obj == id_xdg_surface && op == 0) {
        NEED(12);
        struct msg m; m_init(&m, id_xdg_surface, 4); m_word(&m, rd32(msg + 8));
        if (m_send(&m, -1)) running = 0;
        xdg_configured = 1; dirty = 1;
        if (!running) protocol_failed = 1;
    } else if (id_xdg_toplevel && obj == id_xdg_toplevel && op == 1) {
        running = 0;
    } else if (id_seat && obj == id_seat && op == 0) {
        NEED(12);
        seat_caps = rd32(msg + 8);
    } else if (op == 0 && ((id_buffers[0] && obj == id_buffers[0]) || (id_buffers[1] && obj == id_buffers[1]))) {
        int slot = obj == id_buffers[0] ? 0 : 1;
        buffer_busy[slot] = 0; buffer_releases++;
    } else if (id_keyboard && obj == id_keyboard && op == 1) {
        NEED(20);
        kbd_focus=1;
        gui_trigger_key=0; /* keys pressed from here on are new presses */
        /* Raw records already queued were pressed while another surface had
         * focus (e.g. the Back that just closed it): never replay them here. */
        direct_discard_queued();
    } else if (id_keyboard && obj == id_keyboard && op == 2) {
        NEED(16);
        kbd_focus=0;
        direct_reset_keys(); /* modifiers held while focus leaves are not stuck */
        gui_trigger_key=0; /* child got focus; no queued launch key remains */
    } else if (id_keyboard && obj == id_keyboard && op == 3) {
        NEED(24);
        if (direct_active) wayland_keys_ignored++;
        else on_key(rd32(msg + 16), rd32(msg + 20));
    }
#undef NEED
}

static int pump(int timeout_ms)
{
    while (running) {
        size_t off = 0;
        while (rxhave - off >= 8) {
            uint32_t obj = rd32(rxbuf + off);
            uint32_t word = rd32(rxbuf + off + 4);
            uint32_t size = word >> 16, op = word & 0xffff;
            if (size < 8 || size > sizeof rxbuf || (size & 3)) {
                fprintf(stderr, "invalid event size %u\n", size);
                return -1;
            }
            if (off + size > rxhave)
                break;
            handle_event(rxbuf + off, size, obj, op);
            off += size;
        }
        if (off) {
            memmove(rxbuf, rxbuf + off, rxhave - off);
            rxhave -= off;
            return 0; /* one event batch per tick keeps rendering and timers responsive */
        }
        if (rxhave == sizeof rxbuf)
            return -1;
        /* Also wake for the optional control socket; its work is done by
         * appctl_tick() in the main loop, never here. */
        struct pollfd p[1 + PUMP_EXTRA_FDS];
        p[0].fd = fd; p[0].events = POLLIN; p[0].revents = 0;
        int nfds = 1 + appctl_poll_fds(p + 1, PUMP_EXTRA_FDS);
        if (poll(p, (nfds_t)nfds, timeout_ms) <= 0)
            return 0;
        if (!p[0].revents)
            return 0;   /* only control traffic: never block in recvmsg on the display */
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
        /* EOF used to return 0 ("no events"), so an idle client spun until
         * --max-seconds and then exited 0 after the compositor went away. */
        if (n == 0) { fprintf(stderr, "compositor closed the connection\n"); return -1; }
        if (n < 0) return errno == EINTR ? 0 : -1;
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

/* ------------------------------------------------------------------ render */

static void fill_rect(uint32_t *b, int x, int y, int w, int h, uint32_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > WIDTH) w = WIDTH - x;
    if (y + h > HEIGHT) h = HEIGHT - y;
    for (int row = 0; row < h; row++) {
        uint32_t *p = b + (size_t)(y + row) * WIDTH + x;
        for (int col = 0; col < w; col++)
            p[col] = c;
    }
}

static int text_w(const char *s, int scale)
{
    return (int)strlen(s) * 8 * scale;
}

static void draw_text(uint32_t *b, int x, int y, int scale, const char *s, uint32_t c)
{
    for (; *s; s++, x += 8 * scale) {
        unsigned char ch = (unsigned char)*s;
        if (ch >= 128)
            continue;
        const char *g = font8x8_basic[ch];
        for (int row = 0; row < 8; row++)
            for (int col = 0; col < 8; col++)
                if (g[row] & (1 << col))
                    fill_rect(b, x + col * scale, y + row * scale, scale, scale, c);
    }
}

 #include "tvui-overview.h"
static void appctl_tvui_observe(const char *buf, size_t n);
#define TERM_OUTPUT_HOOK(b, n) appctl_tvui_observe((b), (n))
#include "tvui-terminal.h"
#include "app-control/appctl-tvui.h"
#include "tvui-gui.h"
#include "tvui-headless.h"

static void direct_reset_keys(void)
{
    shift_down=term_shift=term_ctrl=term_alt=0;
}

static void direct_input_tick(void)
{
    if (!direct_active) return;
    direct_polling=1;
    int rc=tvui_evdev_poll(&input_set,0,on_evdev,NULL);
    direct_polling=0;
    if (!direct_active) { tvui_evdev_close(&input_set); return; }
    if (rc<0 || !tvui_evdev_live_count(&input_set)) {
        tvui_evdev_close(&input_set);
        direct_active=0;
        direct_reset_keys();
        fprintf(stderr,"DIRECT_INPUT_FALLBACK reason=%s Wayland keys restored\n",
                rc<0 ? "poll-error" : "disconnected");
    }
}

/* A raw reader has no compositor focus. Yield it before a GUI app opens
 * so the background launcher cannot also react to the foreground app's keys.
 * Keep Wayland for the rest of this session; a new session may opt in again. */
/* Drop raw records already readable (bounded: one poll batch); a dead device
 * is handled by the next direct_input_tick() as usual. */
static void direct_discard_queued(void)
{
    if (!direct_active || direct_polling) return;
    direct_polling=1;
    tvui_evdev_poll(&input_set,0,NULL,NULL);
    direct_polling=0;
    direct_reset_keys();
}

static void direct_yield_to_gui(void)
{
    if (!direct_active) return;
    if (!direct_polling) tvui_evdev_close(&input_set);
    direct_active=0;
    direct_gui_handoff=1;
    direct_reset_keys();
    fprintf(stderr,"DIRECT_INPUT_HANDOFF gui Wayland focus handling restored\n");
}

/* Installed CLI apps reuse the existing terminal; no second output subsystem. */
static int terminal_launch_package(int package_index)
{
    if (package_index<0 || package_index>=installed_package_count) return 0;
    if (term_foreground_busy()) {
        snprintf(app_notice,sizeof app_notice,"A terminal program is still running.");
        return 0;
    }
    const char *loader=getenv("AU8000_LOADER");
    char command[2048];
    if (!loader || !pkg_command(&installed_packages[package_index],loader,command,sizeof command)) {
        snprintf(app_notice,sizeof app_notice,"Package or runtime is unavailable; use the PC launcher.");
        return 0;
    }
    if (installed_packages[package_index].gui)
        return gui_start(command,installed_packages[package_index].id,installed_packages[package_index].name);
    terminal_enter();
    if (term_master<0 || term_pty_write("\x15",1) ||
        term_pty_write(command,strlen(command)) || term_pty_write("\r",1)) {
        snprintf(app_notice,sizeof app_notice,"Could not submit package to the terminal.");
        return 0;
    }
    panel=1; dirty=1; return 1;
}

static void render(uint32_t *fb)
{
    if (panel) {
        if (panel == 1 && term_is_active()) { terminal_render(fb); return; }
        render_overview(fb);
        if (panel == 1)
            draw_text(fb, 1100, HEIGHT - 110, 2, "F2: INTERACTIVE SHELL", C_DIM);
        return;
    }
    fill_rect(fb, 0, 0, WIDTH, HEIGHT, C_BG);

    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);

    int hour = tm.tm_hour % 12;
    if (hour == 0)
        hour = 12;
    char clockbuf[8];
    if (clock_24h) snprintf(clockbuf, sizeof clockbuf, "%02d:%02d", tm.tm_hour, tm.tm_min);
    else snprintf(clockbuf, sizeof clockbuf, "%d:%02d", hour, tm.tm_min);

    int cs = 20;
    int cw = text_w(clockbuf, cs);
    int cx = (WIDTH - cw) / 2;
    int cy = 120;
    draw_text(fb, cx, cy, cs, clockbuf, C_WHITE);

    const char *ampm = tm.tm_hour < 12 ? "AM" : "PM";
    if (!clock_24h)
        draw_text(fb, cx + cw + 40, cy + 8 * cs - 8 * 7, 7, ampm, C_DIM);

    static const char *wd[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
    static const char *mo[] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
    char datebuf[64];
    snprintf(datebuf, sizeof datebuf, "%s, %s %d", wd[tm.tm_wday], mo[tm.tm_mon], tm.tm_mday);
    int ds = 5;
    draw_text(fb, (WIDTH - text_w(datebuf, ds)) / 2, cy + 8 * cs + 40, ds, datebuf, C_DIM);

    int tw = 360, th = 220, gap = 40;
    int total = N_TILES * tw + (N_TILES - 1) * gap;
    int tx = (WIDTH - total) / 2;
    int ty = 560;
    for (int i = 0; i < N_TILES; i++) {
        int x = tx + i * (tw + gap);
        int focused = (i == focus);
        fill_rect(fb, x, ty, tw, th, focused ? C_FOCUS : C_PANEL);
        if (!focused)
            fill_rect(fb, x, ty, tw, 5, C_PANEL_EDGE);
        int ls = 4;
        draw_text(fb, x + (tw - text_w(tile_labels[i], ls)) / 2,
                  ty + th / 2 - 4 * ls, ls, tile_labels[i],
                  focused ? C_ON_FOCUS : C_TEXT);
    }

    const char *hint = "LEFT / RIGHT  CHOOSE      ENTER  SELECT      BACK  EXIT";
    int hs = 3;
    draw_text(fb, (WIDTH - text_w(hint, hs)) / 2, HEIGHT - 70, hs, hint, C_DIM);

    if (selected >= 0) {
        char selbuf[64];
        snprintf(selbuf, sizeof selbuf, "SELECTED: %s", tile_labels[selected]);
        int ss = 4;
        draw_text(fb, (WIDTH - text_w(selbuf, ss)) / 2, HEIGHT - 160, ss, selbuf, C_FOCUS);
    }
}

static int commit_surface(uint32_t *fb, uint32_t buffer)
{
    (void)fb;
    struct msg m;
    m_init(&m, id_surface, 1);
    m_word(&m, buffer);
    m_word(&m, 0);
    m_word(&m, 0);
    if (m_send(&m, -1)) return -1;
    m_init(&m, id_surface, 2);
    m_word(&m, 0); m_word(&m, 0); m_word(&m, WIDTH); m_word(&m, HEIGHT);
    if (m_send(&m, -1)) return -1;
    m_init(&m, id_surface, 6);
    return m_send(&m, -1);
}

static int settings_app_ok(const char *id)
{
    if (!strcmp(id, "apps")) return 1;
    for (int i = 0; i < APP_COUNT; i++) if (!strcmp(id, app_catalog[i].id)) return 1;
    return 0;
}

int main(int argc, char **argv)
{
    const char *catalog=getenv("AU8000_APP_CATALOG");
    apps_load_packages(catalog && *catalog ? catalog : "/opt/usr/local/au8000/apps/active");
    if (argc > 1 && !strcmp(argv[1], "--selftest-console")) {
        snprintf(command_line, sizeof command_line, "uname -sr; echo CONSOLE_OK");
        console_run(); puts(console_output); return strstr(console_output, "CONSOLE_OK") ? 0 : 1;
    }
    if (argc > 1 && !strcmp(argv[1], "--list-apps")) { apps_list(); return 0; }
    if (argc > 1 && !strcmp(argv[1], "--selftest-apps")) return apps_selftest();
    if (argc > 2 && !strcmp(argv[1], "--check-config")) {   /* validate only; no display needed */
        struct au8_settings c; char cerr[256], out[AU8_SETTINGS_MAX_BYTES];
        if (au8_settings_load(argv[2], &c, settings_app_ok, cerr, sizeof cerr)) { fprintf(stderr, "config: %s\n", cerr); return 2; }
        if (au8_settings_format(&c, out, sizeof out) < 0) return 2;
        fputs(out, stdout); puts("CONFIG_OK"); return 0;
    }
    const char *start_app = NULL, *config_path = NULL, *input_path = NULL;
    char socket_path[108];
    const char *runtime = getenv("XDG_RUNTIME_DIR"), *display = getenv("WAYLAND_DISPLAY");
    if (!display || !*display) display = "wayland-0";
    if (*display == '/') snprintf(socket_path, sizeof socket_path, "%s", display);
    else snprintf(socket_path, sizeof socket_path, "%s/%s", runtime && *runtime ? runtime : "/run", display);
    const char *path = socket_path, *shell_choice = "auto", *control_path = NULL;
    int max_seconds = 300, windowed = 0, headless = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--headless")) headless = 1;
        else if (!strcmp(argv[i], "--block-app-shortcuts")) block_app_shortcuts = 1;
        else if (!strcmp(argv[i], "--mic-input")) mic_input_enabled = 1;
        else if (!strcmp(argv[i], "--path") && i + 1 < argc)
            path = argv[++i];
        else if (!strcmp(argv[i], "--control") && i + 1 < argc)
            control_path = argv[++i];
        else if (!strcmp(argv[i], "--shell") && i + 1 < argc)
            shell_choice = argv[++i];
        else if (!strcmp(argv[i], "--windowed"))
            windowed = 1;
        else if (!strcmp(argv[i], "--app") && i + 1 < argc)
            start_app = argv[++i];
        else if (!strcmp(argv[i], "--max-seconds") && i + 1 < argc)
            { max_seconds = atoi(argv[++i]); max_seconds_cli = 1; }
        else if (!strcmp(argv[i], "--config") && i + 1 < argc)
            config_path = argv[++i];
        else if (!strcmp(argv[i], "--direct-input"))
            direct_input=1;
        else if (!strcmp(argv[i], "--input-path") && i+1<argc)
            input_path=argv[++i];
    }
    /* Precedence: explicit CLI option > --config file value > built-in default.
     * No config file is read unless --config is given; nothing is ever written. */
    static struct au8_settings cfg;
    au8_settings_defaults(&cfg);
    if (config_path) {
        char cerr[256];
        if (au8_settings_load(config_path, &cfg, settings_app_ok, cerr, sizeof cerr)) {
            fprintf(stderr, "config: %s\n", cerr); return 2;
        }
        if (!max_seconds_cli) max_seconds = cfg.max_seconds;
        if (!start_app && cfg.initial_app[0]) start_app = cfg.initial_app;
        clock_24h = cfg.clock_24h;
        files_start_dir = cfg.files_start_dir;
        printf("CONFIG %s tz=%s clock=%s app=%s files=%s max_seconds=%d\n", config_path, cfg.timezone,
               clock_24h ? "24h" : "12h", start_app ? start_app : "-", files_start_dir, max_seconds);
    }

    if (strcmp(shell_choice, "auto") && strcmp(shell_choice, "legacy") && strcmp(shell_choice, "xdg")) {
        fprintf(stderr, "--shell must be auto, legacy or xdg\n"); return 2;
    }
    if (max_seconds < 0 || max_seconds > 300) { fprintf(stderr, "--max-seconds must be 0..300 (0 disables session expiry)\n"); return 2; }
    setenv("TZ", cfg.timezone, 1);   /* default is EST5EDT,M3.2.0,M11.1.0 as before */
    tzset();

    if ((input_path && !direct_input) || (headless && direct_input)) {
        fprintf(stderr,"direct input requires a visible --direct-input session\n"); return 2;
    }
    if (headless) return headless_session(control_path, start_app, max_seconds);

    struct sockaddr_un sa;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) { perror("connect"); return 2; }

    fcntl(fd, F_SETFD, FD_CLOEXEC);
    struct msg m;
    id_registry = next_id++;
    m_init(&m, 1, 1);
    m_word(&m, id_registry);
    if (m_send(&m, -1) || roundtrip()) { printf("registry failed\n"); return 3; }
    using_xdg = strcmp(shell_choice, "legacy") && name_xdg_wm;
    if (!strcmp(shell_choice, "xdg") && !name_xdg_wm) { fprintf(stderr, "xdg-shell unavailable\n"); return 4; }
    if (!name_compositor || !name_shm || (!using_xdg && !name_shell)) {
        fprintf(stderr, "missing compositor, shared memory or supported shell\n"); return 4;
    }
#define BIND(global, iface, ver, newid) do { \
        m_init(&m, id_registry, 0); m_word(&m, (global)); m_str(&m, (iface)); \
        m_word(&m, (ver)); m_word(&m, (newid)); if (m_send(&m, -1)) return 5; \
    } while (0)
    id_compositor = next_id++; BIND(name_compositor, "wl_compositor", ver_compositor < 4 ? ver_compositor : 4, id_compositor);
    id_shm = next_id++; BIND(name_shm, "wl_shm", 1, id_shm);
    if (using_xdg) { id_xdg_wm = next_id++; BIND(name_xdg_wm, "xdg_wm_base", 1, id_xdg_wm); }
    else { id_shell = next_id++; BIND(name_shell, "wl_shell", 1, id_shell); }
    if (name_seat) { id_seat = next_id++; BIND(name_seat, "wl_seat", ver_seat < 4 ? ver_seat : 4, id_seat); }
    if (name_policy) { id_policy = next_id++; BIND(name_policy, "tizen_policy", 7, id_policy); }
    if ((block_app_shortcuts || mic_input_enabled) && name_keyrouter) {
        id_keyrouter = next_id++; BIND(name_keyrouter, "tizen_keyrouter", 1, id_keyrouter);
    }
    if (roundtrip()) return 5;
    if (seat_caps & 2) {
        id_keyboard = next_id++; m_init(&m, id_seat, 1); m_word(&m, id_keyboard);
        if (m_send(&m, -1)) return 5;
    }
    id_surface = next_id++;
    m_init(&m, id_compositor, 0);
    m_word(&m, id_surface);
    if (m_send(&m, -1)) return 5;

    if (using_xdg) {
        id_xdg_surface = next_id++;
        m_init(&m, id_xdg_wm, 2); m_word(&m, id_xdg_surface); m_word(&m, id_surface);
        if (m_send(&m, -1)) return 5;
        id_xdg_toplevel = next_id++;
        m_init(&m, id_xdg_surface, 1); m_word(&m, id_xdg_toplevel);
        if (m_send(&m, -1)) return 5;
        m_init(&m, id_xdg_toplevel, 2); m_str(&m, "AU8000"); if (m_send(&m, -1)) return 5;
        m_init(&m, id_xdg_toplevel, 3); m_str(&m, "au8000.ui"); if (m_send(&m, -1)) return 5;
        if (!windowed) { m_init(&m, id_xdg_toplevel, 11); m_word(&m, 0); if (m_send(&m, -1)) return 5; }
        /* The first commit is deliberately empty; wait for and acknowledge configure. */
        m_init(&m, id_surface, 6); if (m_send(&m, -1)) return 5;
    } else {
        id_shell_surface = next_id++;
        m_init(&m, id_shell, 0); m_word(&m, id_shell_surface); m_word(&m, id_surface);
        if (m_send(&m, -1)) return 5;
        m_init(&m, id_shell_surface, 8); m_str(&m, "AU8000"); if (m_send(&m, -1)) return 5;
        if (windowed) m_init(&m, id_shell_surface, 3);
        else { m_init(&m, id_shell_surface, 5); m_word(&m, 0); m_word(&m, 0); m_word(&m, 0); }
        if (m_send(&m, -1)) return 5;
    }
    if (id_policy) {
        /* set_appid(pid, appid) — tizen_policy opcode 39 on advertised v7 */
        m_init(&m, id_policy, 39);
        m_word(&m, (uint32_t)getpid());
        m_str(&m, "au8000.ui");
        if (m_send(&m, -1)) return 5;

        /* set_type(surface, win_type) — opcode 10; 2 = fullscreen */
        m_init(&m, id_policy, 10);
        m_word(&m, id_surface);
        m_word(&m, windowed ? 0 : 2);
        if (m_send(&m, -1)) return 5;

        /* activate(surface) — opcode 2; asks for focus and stacking */
        m_init(&m, id_policy, 2);
        m_word(&m, id_surface);
        if (m_send(&m, -1)) return 5;
        printf("tizen_policy: set_appid, set_type(fullscreen), activate\n");
        fflush(stdout);
    }

    if (block_app_shortcuts || mic_input_enabled) {
        if (!id_keyrouter) printf("SHORTCUT_GRAB unavailable: no tizen_keyrouter\n");
        else for (unsigned i=0;i<4;i++) {
            if ((i<3 && !block_app_shortcuts) || (i==3 && !mic_input_enabled)) continue;
            /* set_keygrab(surface, XKB keycode, exclusive=4). Reply is
             * authoritative; a rejection must not be reported as blocked. */
            m_init(&m,id_keyrouter,0); m_word(&m,id_surface);
            m_word(&m,shortcut_xkb[i]); m_word(&m,4);
            if (m_send(&m,-1)) return 5;
        }
    }
    if (roundtrip()) { printf("setup failed\n"); return 6; }
    if (using_xdg) {
        for (int attempt=0; running && !xdg_configured && attempt<100; attempt++) if (pump(50)<0) return 6;
        if (!xdg_configured || !running) { fprintf(stderr, "xdg configure failed\n"); return 6; }
    }
    printf("WAYLAND_BACKEND=%s keyboard=%s buffers=%d\n", using_xdg ? "xdg-shell" : "wl_shell", id_keyboard ? "yes" : "no", BUFFER_COUNT);

    int shm_fd = (int)syscall(SYS_memfd_create, "au8000-ui", 1);
    if (shm_fd < 0) { perror("memfd"); return 7; }
    if (ftruncate(shm_fd, (off_t)POOL_SIZE) < 0) { perror("ftruncate"); return 7; }
    uint32_t *px = mmap(NULL, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (px == MAP_FAILED) { perror("mmap"); return 7; }

    id_pool = next_id++;
    m_init(&m, id_shm, 0);
    m_word(&m, id_pool);
    /* FDs travel only as SCM_RIGHTS, with no placeholder word on the wire. */
    m_word(&m, (uint32_t)POOL_SIZE);
    if (m_send(&m, shm_fd)) return 8;

    for (int slot=0; slot<BUFFER_COUNT; slot++) {
        id_buffers[slot] = next_id++;
        m_init(&m, id_pool, 0); m_word(&m, id_buffers[slot]);
        m_word(&m, (uint32_t)(slot*SHM_SIZE)); m_word(&m, WIDTH); m_word(&m, HEIGHT);
        m_word(&m, STRIDE); m_word(&m, 0); /* opaque ARGB8888 */
        if (m_send(&m, -1)) return 8;
    }
    if (direct_input) {
        tvui_evdev_set_init(&input_set);
        int devices=0;
        if (input_path)
            devices=tvui_evdev_open_path(&input_set,input_path)==0 ? 1 : 0;
        else if (tvui_evdev_discover(&input_set)>0)
            devices=tvui_evdev_select_captured_remote(&input_set);
        /* Choose only the unique owner-captured name/capability profile.
         * Missing/ambiguous profiles keep Wayland rather than guessing. */
        direct_active=devices==1;
        if (!direct_active) tvui_evdev_close(&input_set);
        for (size_t i=0;i<input_set.count;i++)
            if (input_set.devices[i].fd>=0 && !input_set.devices[i].dead)
                snprintf(direct_path,sizeof direct_path,"%s",input_set.devices[i].path);
        printf("DIRECT_INPUT requested=1 active=%d devices=%d path=%s\n",
               direct_active,devices,direct_path[0] ? direct_path : "(none)");
        fflush(stdout);
    }
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    printf("AU8000 UI running\n");
    fflush(stdout);

    if (start_app && !apps_start(start_app)) { fprintf(stderr, "Unknown app: %s\n", start_app); close(fd); return 2; }
    if (control_path) {
        char err[256];
        if (appctl_start(control_path, err, sizeof err)) {
            fprintf(stderr, "control: %s\n", err);
            terminal_leave(); apps_cleanup(); close(fd);
            return 2;
        }
        /* SIGTERM/SIGINT/SIGHUP end the loop normally so the socket is removed. */
        signal(SIGTERM, request_stop); signal(SIGINT, request_stop); signal(SIGHUP, request_stop);
        printf("CONTROL_SOCKET %s\n", control_path); fflush(stdout);
    }

    int mapped = 0;
    time_t panel_tick = 0;
    while (running) {
        time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        if (tm.tm_min != last_minute) {
            last_minute = tm.tm_min;
            dirty = 1;
        }
        apps_tick();
        if (gui_tick()) dirty=1;
        if (!running || stop_requested) break;
        appctl_tvui_ticks++;
        if (appctl_tick()) dirty = 1;
        if (sysp_tick()) dirty = 1;
        if (!running) break;   /* a control request may start the browser handoff */
        if (panel && time(NULL) - panel_tick >= 2) { dirty = 1; panel_tick = time(NULL); }
        if (dirty) {
            int slot = buffer_busy[0] ? 1 : 0;
            if (!buffer_busy[slot]) {
                uint32_t *canvas = (uint32_t *)((unsigned char *)px + slot*SHM_SIZE);
                render(canvas);
                if (mic_pressed) {
                    fill_rect(canvas,WIDTH-510,20,480,62,0xFF8B2020u);
                    draw_text(canvas,WIDTH-485,38,4,"MIC HELD",C_WHITE);
                }
                if (commit_surface(canvas, id_buffers[slot])) { printf("commit failed\n"); protocol_failed = 1; break; }
                buffer_busy[slot] = 1; frames_committed++; dirty = 0;
                if (!mapped) {
                    if (id_policy) { m_init(&m, id_policy, 2); m_word(&m, id_surface); if (m_send(&m, -1)) break; }
                    mapped = 1; printf("first frame committed\n"); fflush(stdout);
                }
            }
        }
        if (selected >= 0) {
            clock_gettime(CLOCK_MONOTONIC, &now);
            long ms = (now.tv_sec - sel_at.tv_sec) * 1000L +
                      (now.tv_nsec - sel_at.tv_nsec) / 1000000L;
            if (ms > 1500) {
                selected = -1;
                dirty = 1;
            }
        }
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (mic_pressed && (uint64_t)now.tv_sec*1000u+(uint64_t)now.tv_nsec/1000000u-mic_pressed_at>10000u) {mic_pressed=0;dirty=1;}
        if (max_seconds > 0 && now.tv_sec - start.tv_sec >= max_seconds)
            break;
        if (terminal_tick()) dirty = 1;
        direct_input_tick();
        if (pump(200) < 0) { protocol_failed = 1; break; }
    }

    if (control_path) {
        int removed = appctl_stop();
        printf(removed > 0 ? "CONTROL_SOCKET_REMOVED %s\n" : "CONTROL_SOCKET_LEFT %s (path no longer our socket)\n",
               control_path);
    }
    if (direct_input) tvui_evdev_close(&input_set);
    terminal_leave();
    apps_cleanup();
    gui_cleanup();
    if (sysp_ready) sp_sampler_close(&sysp_sampler);
    printf("RESULT focus=%d selected=%d frames=%u releases=%u backend=%s\n", focus, selected, frames_committed, buffer_releases, using_xdg ? "xdg-shell" : "wl_shell");
    if (id_keyrouter) {
        for (unsigned i=0;i<4;i++) if (shortcut_grab_mask&(1u<<i)) {
            m_init(&m,id_keyrouter,1); m_word(&m,id_surface); m_word(&m,shortcut_xkb[i]); m_send(&m,-1);
        }
        /* Disconnect also releases all compositor-owned resources. */
    }
    close(fd);
    return protocol_failed ? 1 : 0;
}
