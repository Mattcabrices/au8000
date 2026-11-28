/*
 * appctl.h — optional local control socket for the AU8000 UI (protocol AUC1).
 *
 * Header-only, no UI dependencies: the includer supplies one dispatch
 * function. Designed for the existing single-threaded main loop: every call
 * is non-blocking and bounded, and appctl_poll_fds() lets the loop's poll()
 * wake for control traffic.
 *
 * Wire format (all integers little-endian):
 *   request  "AUC1" | u32 op | u32 flags | u32 length | payload[length]
 *   reply    "AUR1" | u32 result | u32 op | u32 length | payload[length]
 * Limits: request payload <= APPCTL_MAX_REQUEST, reply payload <= APPCTL_MAX_REPLY.
 * A connection may carry several requests, strictly one at a time. After a
 * framing error (bad magic, oversized length) the server sends one error
 * reply and closes the connection, because the stream can no longer be
 * resynchronised.
 *
 * Security: the socket exists only when the launcher passes an explicit path.
 * Its parent directory must be a real directory owned by this user with no
 * group/other write permission; an existing path is never replaced; the
 * socket is mode 0600; peers must have the same uid (or uid 0); every
 * descriptor is close-on-exec; on stop, the path is unlinked only if it is
 * still the socket this process created (same device and inode).
 */
#ifndef APPCTL_H
#define APPCTL_H

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define APPCTL_VERSION        1
#define APPCTL_HEADER         16
#define APPCTL_MAX_REQUEST    4096
#define APPCTL_MAX_REPLY      65536
#define APPCTL_MAX_CLIENTS    4
#define APPCTL_IDLE_MS        5000    /* close a client idle this long (also mid-request) */
#define APPCTL_TICK_BYTES     65536   /* bytes read per tick, all clients together */
#define APPCTL_TICK_ACCEPTS   4

enum appctl_op {
    APPCTL_OP_STATUS = 1, APPCTL_OP_SUBMIT = 2, APPCTL_OP_OUTPUT = 3,
    APPCTL_OP_INTERRUPT = 4, APPCTL_OP_OPEN = 5, APPCTL_OP_SCREEN = 6,
};
enum appctl_result {
    APPCTL_OK = 0, APPCTL_BAD_MAGIC = 1, APPCTL_BAD_OP = 2, APPCTL_TOO_LARGE = 3,
    APPCTL_BAD_PAYLOAD = 4, APPCTL_BUSY = 5, APPCTL_NO_TERMINAL = 6, APPCTL_UNKNOWN_APP = 7,
    APPCTL_WRITE_FAILED = 8, APPCTL_DENIED = 9, APPCTL_SERVER_FULL = 10, APPCTL_INTERNAL = 11,
};
/* Request flags (meaning depends on the operation). */
#define APPCTL_F_FORCE    1u   /* SUBMIT/OPEN: proceed even if a foreground job is running */
#define APPCTL_F_NO_CLEAR 2u   /* SUBMIT: do not send ^U to clear pending shell input first */
#define APPCTL_F_RESTART  4u   /* SUBMIT: restart the shell if it has exited */

struct appctl_reply {
    uint32_t result;
    uint32_t len;
    unsigned char *data;   /* capacity APPCTL_MAX_REPLY, owned by the server */
};

/* Supplied by the includer. Must not block; returns nonzero if the UI changed. */
static int appctl_dispatch(uint32_t op, uint32_t flags, const unsigned char *payload, uint32_t len,
                           struct appctl_reply *reply);

struct appctl_client {
    int fd;
    unsigned char in[APPCTL_HEADER + APPCTL_MAX_REQUEST];
    size_t in_len;
    unsigned char out[APPCTL_HEADER + APPCTL_MAX_REPLY];
    size_t out_len, out_sent;
    int close_after;              /* close once the reply is flushed */
    struct timespec last;
};

static struct {
    int listen_fd;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    dev_t dev;
    ino_t ino;
    struct appctl_client clients[APPCTL_MAX_CLIENTS];
    unsigned char reply_buf[APPCTL_MAX_REPLY];
    unsigned long requests, rejected;
} appctl = { .listen_fd = -1 };

static long appctl_ms_since(const struct timespec *t)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - t->tv_sec) * 1000L + (now.tv_nsec - t->tv_nsec) / 1000000L;
}

static uint32_t appctl_rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void appctl_wr32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

/* Returns 0, or -1 with a message in err. Never removes an existing path. */
static int appctl_start(const char *path, char *err, size_t errsize)
{
    struct sockaddr_un sa;
    if (appctl.listen_fd >= 0) { snprintf(err, errsize, "control socket already started"); return -1; }
    if (!path || path[0] != '/' || strlen(path) >= sizeof sa.sun_path) {
        snprintf(err, errsize, "control path must be absolute and shorter than %zu bytes", sizeof sa.sun_path);
        return -1;
    }
    char dir[sizeof sa.sun_path];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash == dir) dir[1] = 0; else *slash = 0;
    struct stat st;
    if (lstat(dir, &st) || !S_ISDIR(st.st_mode)) {
        snprintf(err, errsize, "control directory %s is missing or not a real directory", dir);
        return -1;
    }
    if (st.st_uid != geteuid() || (st.st_mode & 022)) {
        snprintf(err, errsize, "control directory %s must be owned by uid %u without group/other write",
                 dir, (unsigned)geteuid());
        return -1;
    }
    if (!lstat(path, &st) || errno != ENOENT) {
        snprintf(err, errsize, "refusing to use %s: path already exists (it is never removed automatically)", path);
        return -1;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) { snprintf(err, errsize, "socket: %s", strerror(errno)); return -1; }
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, path, strlen(path) + 1);
    mode_t old = umask(0177);
    int rc = bind(fd, (struct sockaddr *)&sa, sizeof sa);
    int bind_err = errno;
    umask(old);
    if (rc) { close(fd); snprintf(err, errsize, "bind %s: %s", path, strerror(bind_err)); return -1; }
    if (lstat(path, &st) || !S_ISSOCK(st.st_mode) || chmod(path, 0600) || listen(fd, APPCTL_MAX_CLIENTS)) {
        snprintf(err, errsize, "control socket setup failed: %s", strerror(errno));
        if (!lstat(path, &st) && S_ISSOCK(st.st_mode)) unlink(path);
        close(fd);
        return -1;
    }
    appctl.listen_fd = fd;
    appctl.dev = st.st_dev;
    appctl.ino = st.st_ino;
    snprintf(appctl.path, sizeof appctl.path, "%s", path);
    for (int i = 0; i < APPCTL_MAX_CLIENTS; i++) appctl.clients[i].fd = -1;
    return 0;
}

static void appctl_drop(struct appctl_client *c)
{
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    c->in_len = c->out_len = c->out_sent = 0;
    c->close_after = 0;
}

/* Closes everything; unlinks the path only if it is still our socket. Returns
 * 1 if unlinked, 0 if nothing to do, -1 if the path was replaced (left alone). */
static int appctl_stop(void)
{
    if (appctl.listen_fd < 0) return 0;
    for (int i = 0; i < APPCTL_MAX_CLIENTS; i++) appctl_drop(&appctl.clients[i]);
    close(appctl.listen_fd);
    appctl.listen_fd = -1;
    struct stat st;
    if (!lstat(appctl.path, &st) && S_ISSOCK(st.st_mode) && st.st_dev == appctl.dev && st.st_ino == appctl.ino)
        return unlink(appctl.path) ? -1 : 1;
    return -1;
}

static void appctl_queue_reply(struct appctl_client *c, uint32_t op, uint32_t result,
                               const unsigned char *data, uint32_t len)
{
    if (len > APPCTL_MAX_REPLY) { len = 0; result = APPCTL_INTERNAL; }
    memcpy(c->out, "AUR1", 4);
    appctl_wr32(c->out + 4, result);
    appctl_wr32(c->out + 8, op);
    appctl_wr32(c->out + 12, len);
    if (len) memcpy(c->out + APPCTL_HEADER, data, len);
    c->out_len = APPCTL_HEADER + len;
    c->out_sent = 0;
}

static int appctl_peer_allowed(int fd)
{
#ifdef SO_PEERCRED
    struct ucred cred;
    socklen_t n = sizeof cred;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &n)) return 0;
    return cred.uid == geteuid() || cred.uid == 0;
#else
    (void)fd;
    return 1;
#endif
}

static void appctl_accept(void)
{
    for (int n = 0; n < APPCTL_TICK_ACCEPTS; n++) {
        int fd = accept4(appctl.listen_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0) return;
        struct appctl_client *slot = NULL;
        for (int i = 0; i < APPCTL_MAX_CLIENTS; i++) if (appctl.clients[i].fd < 0) { slot = &appctl.clients[i]; break; }
        if (!slot || !appctl_peer_allowed(fd)) {
            unsigned char r[APPCTL_HEADER];
            memcpy(r, "AUR1", 4);
            appctl_wr32(r + 4, slot ? APPCTL_DENIED : APPCTL_SERVER_FULL);
            appctl_wr32(r + 8, 0); appctl_wr32(r + 12, 0);
            ssize_t ignored = send(fd, r, sizeof r, MSG_NOSIGNAL | MSG_DONTWAIT);
            (void)ignored;
            close(fd);
            appctl.rejected++;
            continue;
        }
        slot->fd = fd;
        slot->in_len = slot->out_len = slot->out_sent = 0;
        slot->close_after = 0;
        clock_gettime(CLOCK_MONOTONIC, &slot->last);
    }
}

/* Parse one complete request if available. Returns nonzero if the UI changed. */
static int appctl_process(struct appctl_client *c)
{
    if (c->out_len || c->in_len < APPCTL_HEADER) return 0;
    uint32_t op = appctl_rd32(c->in + 4), flags = appctl_rd32(c->in + 8), len = appctl_rd32(c->in + 12);
    if (memcmp(c->in, "AUC1", 4)) {
        appctl_queue_reply(c, 0, APPCTL_BAD_MAGIC, NULL, 0);
        c->close_after = 1; return 0;
    }
    if (len > APPCTL_MAX_REQUEST) {
        appctl_queue_reply(c, op, APPCTL_TOO_LARGE, NULL, 0);
        c->close_after = 1; return 0;
    }
    if (c->in_len < APPCTL_HEADER + len) return 0;
    struct appctl_reply r = { APPCTL_INTERNAL, 0, appctl.reply_buf };
    int changed = appctl_dispatch(op, flags, c->in + APPCTL_HEADER, len, &r);
    appctl.requests++;
    appctl_queue_reply(c, op, r.result, r.data, r.len);
    size_t used = APPCTL_HEADER + len;
    memmove(c->in, c->in + used, c->in_len - used);
    c->in_len -= used;
    return changed;
}

/* One bounded pass over the listener and clients. Returns nonzero if the UI changed. */
static int appctl_tick(void)
{
    if (appctl.listen_fd < 0) return 0;
    int changed = 0;
    size_t budget = APPCTL_TICK_BYTES;
    appctl_accept();
    for (int i = 0; i < APPCTL_MAX_CLIENTS; i++) {
        struct appctl_client *c = &appctl.clients[i];
        if (c->fd < 0) continue;
        /* Flush pending reply first (partial writes are resumed next tick). */
        while (c->out_sent < c->out_len) {
            ssize_t n = send(c->fd, c->out + c->out_sent, c->out_len - c->out_sent, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (n > 0) { c->out_sent += (size_t)n; clock_gettime(CLOCK_MONOTONIC, &c->last); continue; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            appctl_drop(c); break;
        }
        if (c->fd < 0) continue;
        if (c->out_len && c->out_sent == c->out_len) {
            c->out_len = c->out_sent = 0;
            if (c->close_after) { appctl_drop(c); continue; }
        }
        /* Read only while no reply is pending: one request at a time per client. */
        if (!c->out_len && budget) {
            size_t room = sizeof c->in - c->in_len;
            if (room > budget) room = budget;
            if (room) {
                ssize_t n = recv(c->fd, c->in + c->in_len, room, MSG_DONTWAIT);
                if (n > 0) { c->in_len += (size_t)n; budget -= (size_t)n; clock_gettime(CLOCK_MONOTONIC, &c->last); }
                else if (n == 0) { appctl_drop(c); continue; }
                else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) { appctl_drop(c); continue; }
            }
            changed |= appctl_process(c);
            /* Try to send the new reply immediately; most fit in one write. */
            if (c->out_len) {
                ssize_t n = send(c->fd, c->out, c->out_len, MSG_NOSIGNAL | MSG_DONTWAIT);
                if (n > 0) c->out_sent = (size_t)n;
                if (c->out_sent == c->out_len) {
                    c->out_len = c->out_sent = 0;
                    if (c->close_after) { appctl_drop(c); continue; }
                }
            }
        }
        if (appctl_ms_since(&c->last) > APPCTL_IDLE_MS) appctl_drop(c);
    }
    return changed;
}

/* Fill pollfds for the main loop's poll(). Returns how many were written. */
static int appctl_poll_fds(struct pollfd *p, int max)
{
    int n = 0;
    if (appctl.listen_fd < 0) return 0;
    if (n < max) { p[n].fd = appctl.listen_fd; p[n].events = POLLIN; p[n].revents = 0; n++; }
    for (int i = 0; i < APPCTL_MAX_CLIENTS && n < max; i++) {
        struct appctl_client *c = &appctl.clients[i];
        if (c->fd < 0) continue;
        p[n].fd = c->fd;
        p[n].events = c->out_len ? POLLOUT : POLLIN;
        p[n].revents = 0;
        n++;
    }
    return n;
}

#endif /* APPCTL_H */
