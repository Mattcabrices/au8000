/*
 * auwl — minimal static Wayland shared-memory client SDK for AU8000 GUI apps.
 *
 * Provenance: the wire protocol logic (message marshalling with SCM_RIGHTS fd
 * passing and short-write completion, event pump with NEED() truncation checks
 * and EOF detection, registry with advertised-version-aware binds, xdg-shell
 * ping/configure/ack handling, legacy wl_shell ping/fullscreen, optional seat
 * keyboard, two wl_shm buffers in one memfd pool released by wl_buffer.release,
 * optional tizen_policy activation) is factored out of the demonstrated AU8000
 * client tools/tvui-prototype.c (sha256 ebda4405c7cabc1472765df60e4b27f1
 * 172c2a218d12a27c074b385edb403f1b, 2026-11-26). It was restructured so all
 * state lives in struct auwl (no globals) and the renderer/launcher logic of
 * the prototype is not included. Same project, no third-party code; the only
 * external asset used by auwl-draw.h is the public-domain font8x8_basic.h.
 *
 * Contract summary (details in the comments below and in
 * userspace/gui-app-sdk-report.md):
 *   - Fixed size. Buffers are cfg.width x cfg.height ARGB8888 (opaque, stride
 *     width*4) and are never reallocated. A size suggested by xdg_toplevel
 *     .configure is recorded (auwl.suggested_w/h) and acknowledged, but the
 *     client keeps committing its fixed-size buffers; the compositor may scale,
 *     crop or letterbox them. Fullscreen 1920x1080 on the TV is the intended use.
 *   - Two buffers. draw() is called only with a buffer the compositor has
 *     released (or never received); it must repaint the whole frame because the
 *     free buffer holds content from an older frame. A held buffer is never
 *     passed to draw() and never written by the SDK.
 *   - Keyboard optional. Without a wl_seat, or with a seat lacking the keyboard
 *     capability, the app runs and draws; key() is simply never called.
 *   - Exit. auwl_run() returns AUWL_OK when the app calls auwl_quit(), the
 *     compositor sends xdg_toplevel.close, the stop flag is set, or the optional
 *     deadline expires (auwl.stop_reason says which). Compositor EOF returns
 *     AUWL_E_CLOSED; malformed/truncated events and wl_display.error return
 *     AUWL_E_PROTOCOL. All errors are nonzero.
 *   - Bounded work. One poll + at most one recvmsg (<= AUWL_RXBUF bytes) and
 *     dispatch of the complete events in that buffer per loop iteration; at most
 *     one draw per iteration.
 *   - Static-link friendly: libc + Linux syscalls only (socket, sendmsg, recvmsg,
 *     poll, memfd_create, mmap). No libwayland, no dynamic loading.
 */
#ifndef AUWL_H
#define AUWL_H

#include <stdint.h>
#include <stddef.h>
#include <signal.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUWL_VERSION "0.1.0"
#define AUWL_BUFFERS 2
#define AUWL_RXBUF 16384
#define AUWL_MAX_DIM 4096

enum auwl_shell { AUWL_SHELL_AUTO = 0, AUWL_SHELL_XDG = 1, AUWL_SHELL_LEGACY = 2 };

/* Status codes. Stable; apps may use them directly as process exit codes. */
enum auwl_status {
    AUWL_OK = 0,
    AUWL_E_PROTOCOL = 1,       /* malformed/truncated event, wl_display.error */
    AUWL_E_ARGS = 2,           /* invalid auwl_config */
    AUWL_E_CONNECT = 3,        /* socket()/connect() to the compositor failed */
    AUWL_E_MISSING_GLOBAL = 4, /* no wl_compositor, wl_shm or requested shell */
    AUWL_E_SETUP = 5,          /* send or roundtrip failed during setup */
    AUWL_E_CONFIGURE = 6,      /* xdg_surface.configure never arrived */
    AUWL_E_SHM = 7,            /* memfd/ftruncate/mmap failed */
    AUWL_E_CLOSED = 8,         /* compositor closed the connection (EOF) */
    AUWL_E_SEND = 9            /* request send failed while running */
};

enum auwl_stop {
    AUWL_STOP_NONE = 0, AUWL_STOP_APP, AUWL_STOP_CLOSE, AUWL_STOP_SIGNAL, AUWL_STOP_DEADLINE, AUWL_STOP_ERROR
};

#include "auwl-fb.h"   /* struct auwl_fb */

struct auwl;

struct auwl_config {
    int width, height;            /* required, 1..AUWL_MAX_DIM; fixed for the lifetime */
    const char *title;            /* required, shown by the shell */
    const char *app_id;           /* required, xdg app_id and tizen_policy appid */
    enum auwl_shell shell;        /* AUTO prefers xdg_wm_base, falls back to wl_shell */
    int windowed;                 /* 0 = request fullscreen (default), 1 = toplevel window */
    const char *socket_path;      /* NULL: $WAYLAND_DISPLAY (absolute) or $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY,
                                     defaults wayland-0 and /run as the prototype */
    int use_tizen_policy;         /* 1: if tizen_policy v>=7 is advertised, set_appid/set_type/activate */
    int max_seconds;              /* 0: no deadline; otherwise auwl_run stops with AUWL_STOP_DEADLINE */
    int idle_ms;                  /* poll timeout per iteration; 0 -> 200 */
    volatile sig_atomic_t *stop_flag; /* optional: nonzero ends auwl_run (AUWL_STOP_SIGNAL); signal-safe */
    void *user;
    /* Paint the whole frame. Called only when a redraw is pending and a buffer is free. */
    void (*draw)(void *user, const struct auwl_fb *fb);
    /* Linux input key code, pressed 1 / released 0. Return nonzero to request a redraw. */
    int (*key)(void *user, uint32_t key, int pressed);
    /* Optional, once per loop iteration (<= idle_ms apart). Return nonzero to request a redraw. */
    int (*tick)(void *user);
};

/* All fields are private to auwl.c except the read-only ones marked PUBLIC. */
struct auwl {
    struct auwl_config cfg;
    int fd, shm_fd;
    uint32_t *pool;
    size_t pool_size, buf_size;
    uint32_t next_id;
    uint32_t id_registry, id_cb;
    uint32_t name_compositor, name_shm, name_shell, name_seat, name_policy, name_xdg_wm;
    uint32_t ver_compositor, ver_seat;
    uint32_t id_compositor, id_shm, id_shell, id_seat, id_policy, id_xdg_wm;
    uint32_t id_surface, id_shell_surface, id_xdg_surface, id_xdg_toplevel, id_pool, id_keyboard;
    uint32_t id_buffers[AUWL_BUFFERS];
    int buffer_busy[AUWL_BUFFERS];
    int cb_pending, running, failed, setup_done, xdg_configured, dirty, mapped;
    unsigned char rx[AUWL_RXBUF];
    size_t rxhave;
    /* PUBLIC, read-only */
    int using_xdg;                /* 1 xdg-shell, 0 wl_shell */
    int has_keyboard;
    uint32_t seat_caps;
    int suggested_w, suggested_h; /* last xdg_toplevel.configure size (0 = client decides) */
    unsigned frames, releases, configures, pings, keys;
    enum auwl_stop stop_reason;
    int status;                   /* last auwl_status */
    char error[160];              /* human-readable reason for a nonzero status */
};

/* Connect, bind globals, create the surface/role, wait for the first xdg
 * configure, create the shm pool and both buffers. Returns AUWL_OK or an
 * error code (app->error explains). On error, call auwl_destroy(). */
int auwl_init(struct auwl *app, const struct auwl_config *cfg);
/* Event/draw loop. Returns AUWL_OK on a clean stop, else a nonzero status. */
int auwl_run(struct auwl *app);
/* Request a redraw / a clean stop. Not async-signal-safe: use cfg.stop_flag from handlers. */
void auwl_redraw(struct auwl *app);
void auwl_quit(struct auwl *app);
/* Close the connection, unmap and close the pool. Safe after any auwl_init result, and twice. */
void auwl_destroy(struct auwl *app);
const char *auwl_status_name(int status);
const char *auwl_stop_name(enum auwl_stop reason);

#ifdef __cplusplus
}
#endif
#endif
