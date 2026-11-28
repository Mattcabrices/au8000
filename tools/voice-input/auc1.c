/* auc1.c — one-shot AUC1 SUBMIT client. Text stays text; no shell. */
#include "voice.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define APPCTL_OP_SUBMIT 2u
#define APPCTL_HEADER 16u

static const char *const result_names[] = {
    "OK",       "BAD_MAGIC", "BAD_OP",   "TOO_LARGE", "BAD_PAYLOAD",
    "BUSY",     "NO_TERMINAL", "UNKNOWN_APP", "WRITE_FAILED", "DENIED",
    "SERVER_FULL", "INTERNAL"};

const char *vi_auc1_result_name(uint32_t result)
{
    if (result < sizeof(result_names) / sizeof(result_names[0])) {
        return result_names[result];
    }
    return "UNKNOWN";
}

static int64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* 0 ready, -1 timeout, -2 poll error, -3 hangup/error condition. */
static int wait_fd(int fd, short events, int64_t deadline)
{
    for (;;) {
        int64_t rem = deadline - now_ms();
        struct pollfd p;
        int r;
        if (rem <= 0) {
            return -1;
        }
        p.fd = fd;
        p.events = events;
        p.revents = 0;
        r = poll(&p, 1, (int)rem);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -2;
        }
        if (r == 0) {
            return -1;
        }
        /* Readable data wins over a simultaneous hangup: a server may send the
         * whole reply and close in one go. */
        if (p.revents & events) {
            return 0;
        }
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            return -3;
        }
    }
}

static int send_all(int fd, const uint8_t *p, size_t n, int64_t deadline,
                    char *err, size_t errcap)
{
    size_t off = 0;
    while (off < n) {
        ssize_t w = send(fd, p + off, n - off, MSG_NOSIGNAL);
        if (w > 0) {
            off += (size_t)w;
            continue;
        }
        if (w == 0) {
            snprintf(err, errcap, "connection closed while sending");
            return VI_EXIT_CONNECT;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int r = wait_fd(fd, POLLOUT, deadline);
            if (r == 0) {
                continue;
            }
            snprintf(err, errcap, r == -1 ? "timed out sending" :
                     r == -3 ? "connection closed while sending" :
                               "poll failed while sending");
            return r == -1 ? VI_EXIT_TIMEOUT : VI_EXIT_CONNECT;
        }
        if (w < 0 && errno == EINTR) {
            continue;
        }
        snprintf(err, errcap, "send: %s", strerror(errno));
        return VI_EXIT_CONNECT;
    }
    return VI_EXIT_OK;
}

static int recv_all(int fd, uint8_t *p, size_t n, int64_t deadline, char *err,
                    size_t errcap)
{
    size_t off = 0;
    while (off < n) {
        ssize_t r = recv(fd, p + off, n - off, 0);
        if (r > 0) {
            off += (size_t)r;
            continue;
        }
        if (r == 0) {
            snprintf(err, errcap, "connection closed before reply");
            return VI_EXIT_PROTOCOL;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int w = wait_fd(fd, POLLIN, deadline);
            if (w == 0) {
                continue;
            }
            snprintf(err, errcap, w == -1 ? "timed out waiting for reply" :
                     w == -3 ? "connection closed before reply" :
                               "poll failed waiting for reply");
            return w == -1 ? VI_EXIT_TIMEOUT : VI_EXIT_PROTOCOL;
        }
        if (errno == EINTR) {
            continue;
        }
        snprintf(err, errcap, "recv: %s", strerror(errno));
        return VI_EXIT_PROTOCOL;
    }
    return VI_EXIT_OK;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

int auc1_submit(const char *socket_path, const char *text, size_t len,
                int timeout_ms, uint32_t *server_result, char *err,
                size_t errcap)
{
    struct sockaddr_un sun;
    uint8_t frame[APPCTL_HEADER + VI_MAX_TEXT_BYTES];
    uint8_t hdr[APPCTL_HEADER];
    uint8_t *payload = NULL;
    int64_t deadline;
    int fd = -1;
    int rc;
    uint32_t result, rop, rlen;
    socklen_t slen;

    if (server_result) {
        *server_result = 0;
    }
    if (vi_text_valid(text, len, err, errcap) != 0) {
        return VI_EXIT_USAGE;
    }
    if (!socket_path || !*socket_path) {
        snprintf(err, errcap, "no control socket path");
        return VI_EXIT_USAGE;
    }
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    if (strlen(socket_path) >= sizeof(sun.sun_path)) {
        snprintf(err, errcap, "control socket path is too long");
        return VI_EXIT_USAGE;
    }
    memcpy(sun.sun_path, socket_path, strlen(socket_path) + 1);
    if (timeout_ms < 100) {
        timeout_ms = 100;
    }
    if (timeout_ms > 60000) {
        timeout_ms = 60000;
    }
    deadline = now_ms() + timeout_ms;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        snprintf(err, errcap, "socket: %s", strerror(errno));
        return VI_EXIT_CONNECT;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (fcntl(fd, F_SETFL, O_NONBLOCK) != 0) {
        snprintf(err, errcap, "fcntl: %s", strerror(errno));
        close(fd);
        return VI_EXIT_CONNECT;
    }
    if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) != 0) {
        if (errno != EINPROGRESS) {
            snprintf(err, errcap, "connect %s: %s", socket_path,
                     strerror(errno));
            close(fd);
            return VI_EXIT_CONNECT;
        }
        rc = wait_fd(fd, POLLOUT, deadline);
        if (rc != 0) {
            snprintf(err, errcap, rc == -1 ? "connect timed out" :
                     "connect failed");
            close(fd);
            return rc == -1 ? VI_EXIT_TIMEOUT : VI_EXIT_CONNECT;
        }
        {
            int soerr = 0;
            slen = sizeof(soerr);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) != 0 ||
                soerr != 0) {
                snprintf(err, errcap, "connect %s: %s", socket_path,
                         strerror(soerr ? soerr : errno));
                close(fd);
                return VI_EXIT_CONNECT;
            }
        }
    }

    memcpy(frame, "AUC1", 4);
    wr32(frame + 4, APPCTL_OP_SUBMIT);
    wr32(frame + 8, 0);
    wr32(frame + 12, (uint32_t)len);
    memcpy(frame + APPCTL_HEADER, text, len);

    rc = send_all(fd, frame, APPCTL_HEADER + len, deadline, err, errcap);
    if (rc != VI_EXIT_OK) {
        close(fd);
        return rc;
    }
    rc = recv_all(fd, hdr, sizeof(hdr), deadline, err, errcap);
    if (rc != VI_EXIT_OK) {
        close(fd);
        return rc;
    }
    if (memcmp(hdr, "AUR1", 4) != 0) {
        snprintf(err, errcap, "bad reply magic");
        close(fd);
        return VI_EXIT_PROTOCOL;
    }
    result = rd32(hdr + 4);
    rop = rd32(hdr + 8);
    rlen = rd32(hdr + 12);
    if (rop != APPCTL_OP_SUBMIT) {
        snprintf(err, errcap, "reply op %u does not match SUBMIT", rop);
        close(fd);
        return VI_EXIT_PROTOCOL;
    }
    if (rlen > VI_MAX_REPLY_BYTES) {
        snprintf(err, errcap, "reply length %u exceeds the cap", rlen);
        close(fd);
        return VI_EXIT_PROTOCOL;
    }
    if (rlen > 0) {
        payload = malloc(rlen);
        if (!payload) {
            snprintf(err, errcap, "out of memory reading reply");
            close(fd);
            return VI_EXIT_MEMORY;
        }
        rc = recv_all(fd, payload, rlen, deadline, err, errcap);
        if (rc != VI_EXIT_OK) {
            free(payload);
            close(fd);
            return rc;
        }
    }
    free(payload);
    close(fd);
    if (server_result) {
        *server_result = result;
    }
    if (result == 0) {
        return VI_EXIT_OK;
    }
    snprintf(err, errcap, "app returned %s (%u)", vi_auc1_result_name(result),
             result);
    return (result <= 100u) ? (int)(10u + result) : VI_EXIT_PROTOCOL;
}
