/*
 * au8000-ctl — command-line client for the AU8000 UI control socket (AUC1).
 *
 * One operation per invocation:
 *   au8000-ctl --socket PATH --status
 *   au8000-ctl --socket PATH --command TEXT | --command-hex HEX [--force] [--no-clear] [--restart]
 *   au8000-ctl --socket PATH --output [--since N] [--max BYTES]
 *   au8000-ctl --socket PATH --screen [LINES]
 *   au8000-ctl --socket PATH --interrupt
 *   au8000-ctl --socket PATH --app ID [--force]
 * Options: --timeout SECONDS (1..60, default 5) bounds connect and every I/O step.
 *
 * --command-hex carries the command as hex digits so that no shell or quoting
 * layer between the PC and this program can change it. The decoded bytes are
 * sent verbatim; NUL is rejected by the server.
 *
 * stdout: STATUS/SUBMIT/INTERRUPT/OPEN print the server's key=value text;
 * OUTPUT prints raw terminal bytes; SCREEN prints text lines.
 * stderr: "AUCTL result=NAME" and, for OUTPUT, "AUCTL_OUTPUT start=.. end=.. lost=.. more=..".
 * Exit: 0 OK; 2 usage; 3 connect failed; 4 timeout; 5 protocol error;
 *       10 + server result code for server-reported errors (e.g. 15 BUSY).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

#define MAX_REQUEST 4096
#define MAX_REPLY 65536

static const char *result_names[] = {"OK", "BAD_MAGIC", "BAD_OP", "TOO_LARGE", "BAD_PAYLOAD", "BUSY",
                                     "NO_TERMINAL", "UNKNOWN_APP", "WRITE_FAILED", "DENIED", "SERVER_FULL",
                                     "INTERNAL"};
static int timeout_ms = 5000;
static struct timespec deadline_base;

static void wr32(unsigned char *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (unsigned char)(v >> (8 * i)); }
static uint32_t rd32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const unsigned char *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static int remaining_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long spent = (now.tv_sec - deadline_base.tv_sec) * 1000L + (now.tv_nsec - deadline_base.tv_nsec) / 1000000L;
    return spent >= timeout_ms ? 0 : (int)(timeout_ms - spent);
}

static int wait_fd(int fd, short ev)
{
    for (;;) {
        int left = remaining_ms();
        if (!left) return -1;
        struct pollfd p = { fd, ev, 0 };
        int r = poll(&p, 1, left);
        if (r > 0) return 0;
        if (r == 0) return -1;
        if (errno != EINTR) return -2;
    }
}

static int send_all(int fd, const unsigned char *b, size_t n)
{
    size_t done = 0;
    while (done < n) {
        if (wait_fd(fd, POLLOUT)) return -1;
        ssize_t w = send(fd, b + done, n - done, MSG_NOSIGNAL);
        if (w > 0) done += (size_t)w;
        else if (w < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        else return -2;
    }
    return 0;
}

/* Returns 0, -1 timeout, -2 error/EOF. */
static int recv_all(int fd, unsigned char *b, size_t n)
{
    size_t done = 0;
    while (done < n) {
        int w = wait_fd(fd, POLLIN);
        if (w) return w;
        ssize_t r = recv(fd, b + done, n - done, 0);
        if (r > 0) done += (size_t)r;
        else if (r < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        else return -2;
    }
    return 0;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void usage(void)
{
    fprintf(stderr, "usage: au8000-ctl --socket PATH (--status | --command TEXT | --command-hex HEX |\n"
                    "         --output [--since N] [--max N] | --screen [N] | --interrupt | --app ID)\n"
                    "         [--force] [--no-clear] [--restart] [--timeout SECONDS]\n");
}

int main(int argc, char **argv)
{
    const char *sock = NULL;
    uint32_t op = 0, flags = 0;
    static unsigned char payload[MAX_REQUEST + 1];
    size_t plen = 0;
    unsigned long long since = 0;
    unsigned long max = 0, lines = 0;
    int ops = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        int has = i + 1 < argc;
        if (!strcmp(a, "--socket") && has) sock = argv[++i];
        else if (!strcmp(a, "--status")) { op = 1; ops++; }
        else if (!strcmp(a, "--command") && has) {
            const char *t = argv[++i];
            plen = strlen(t);
            if (plen > MAX_REQUEST) { fprintf(stderr, "command longer than %d bytes\n", MAX_REQUEST); return 2; }
            memcpy(payload, t, plen); op = 2; ops++;
        } else if (!strcmp(a, "--command-hex") && has) {
            const char *h = argv[++i];
            size_t n = strlen(h);
            if (n % 2 || n / 2 > MAX_REQUEST) { fprintf(stderr, "--command-hex needs an even number of hex digits (max %d bytes)\n", MAX_REQUEST); return 2; }
            for (size_t k = 0; k < n; k += 2) {
                int hi = hexval(h[k]), lo = hexval(h[k + 1]);
                if (hi < 0 || lo < 0) { fprintf(stderr, "--command-hex: invalid hex digit\n"); return 2; }
                payload[k / 2] = (unsigned char)(hi << 4 | lo);
            }
            plen = n / 2; op = 2; ops++;
        } else if (!strcmp(a, "--output")) { op = 3; ops++; }
        else if (!strcmp(a, "--since") && has) since = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(a, "--max") && has) max = strtoul(argv[++i], NULL, 10);
        else if (!strcmp(a, "--screen")) {
            op = 6; ops++;
            if (has && argv[i + 1][0] != '-') lines = strtoul(argv[++i], NULL, 10);
        } else if (!strcmp(a, "--interrupt")) { op = 4; ops++; }
        else if (!strcmp(a, "--app") && has) {
            const char *id = argv[++i];
            plen = strlen(id);
            if (plen > 40) { fprintf(stderr, "app id too long\n"); return 2; }
            memcpy(payload, id, plen); op = 5; ops++;
        } else if (!strcmp(a, "--force")) flags |= 1;
        else if (!strcmp(a, "--no-clear")) flags |= 2;
        else if (!strcmp(a, "--restart")) flags |= 4;
        else if (!strcmp(a, "--timeout") && has) {
            long s = strtol(argv[++i], NULL, 10);
            if (s < 1 || s > 60) { fprintf(stderr, "--timeout must be 1..60\n"); return 2; }
            timeout_ms = (int)s * 1000;
        } else { usage(); return 2; }
    }
    if (!sock || ops != 1) { usage(); return 2; }
    if (op == 3) {
        for (int k = 0; k < 8; k++) payload[k] = (unsigned char)(since >> (8 * k));
        wr32(payload + 8, (uint32_t)max);
        plen = 12;
    } else if (op == 6 && lines) { wr32(payload, (uint32_t)lines); plen = 4; }

    struct sockaddr_un sa;
    if (strlen(sock) >= sizeof sa.sun_path) { fprintf(stderr, "socket path too long\n"); return 2; }
    clock_gettime(CLOCK_MONOTONIC, &deadline_base);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) { perror("socket"); return 3; }
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, sock, strlen(sock) + 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa)) {
        if (errno != EINPROGRESS && errno != EAGAIN) { fprintf(stderr, "connect %s: %s\n", sock, strerror(errno)); return 3; }
        if (wait_fd(fd, POLLOUT)) { fprintf(stderr, "connect %s: timed out\n", sock); return 4; }
        int err = 0; socklen_t el = sizeof err;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
        if (err) { fprintf(stderr, "connect %s: %s\n", sock, strerror(err)); return 3; }
    }
    static unsigned char req[16 + MAX_REQUEST];
    memcpy(req, "AUC1", 4);
    wr32(req + 4, op); wr32(req + 8, flags); wr32(req + 12, (uint32_t)plen);
    memcpy(req + 16, payload, plen);
    int s = send_all(fd, req, 16 + plen);
    if (s) { fprintf(stderr, "send: %s\n", s == -1 ? "timed out" : "failed"); close(fd); return s == -1 ? 4 : 5; }
    static unsigned char hdr[16], body[MAX_REPLY];
    s = recv_all(fd, hdr, 16);
    if (s) { fprintf(stderr, "reply header: %s\n", s == -1 ? "timed out" : "connection closed"); close(fd); return s == -1 ? 4 : 5; }
    uint32_t result = rd32(hdr + 4), rop = rd32(hdr + 8), rlen = rd32(hdr + 12);
    if (memcmp(hdr, "AUR1", 4) || rlen > MAX_REPLY || (rop != op && result != 1)) {
        fprintf(stderr, "protocol error: bad reply header\n"); close(fd); return 5;
    }
    s = recv_all(fd, body, rlen);
    close(fd);
    if (s) { fprintf(stderr, "reply body: %s\n", s == -1 ? "timed out" : "connection closed"); return s == -1 ? 4 : 5; }
    const char *name = result < sizeof result_names / sizeof *result_names ? result_names[result] : "UNKNOWN";
    fprintf(stderr, "AUCTL result=%s\n", name);
    if (op == 3 && result == 0) {
        if (rlen < 24) { fprintf(stderr, "protocol error: short OUTPUT reply\n"); return 5; }
        uint32_t f = rd32(body + 16);
        fprintf(stderr, "AUCTL_OUTPUT start=%llu end=%llu lost=%u more=%u\n",
                (unsigned long long)rd64(body), (unsigned long long)rd64(body + 8), f & 1, (f >> 1) & 1);
        fwrite(body + 24, 1, rlen - 24, stdout);
    } else {
        fwrite(body, 1, rlen, stdout);
    }
    fflush(stdout);
    return result == 0 ? 0 : 10 + (int)result;
}
