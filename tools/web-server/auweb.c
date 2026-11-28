/*
 * auweb — tiny read-only static web server for the AU8000 TV.
 *
 * Serves regular files from one root directory over plain HTTP (TLS is done
 * by the Cloudflare tunnel in front). Deliberately small:
 *   - GET and HEAD only; one request per connection (Connection: close).
 *   - One connection at a time, 5 s receive/send timeouts, 8 KiB request cap.
 *   - Paths limited to [A-Za-z0-9._-/]; no "..", no hidden components, no
 *     symlinks anywhere in the path (each component opened with O_NOFOLLOW).
 *   - Only regular files up to 32 MiB. "/" and "dir/" map to index.html.
 *   - No CGI, no directory listings, no uploads, nothing executes.
 * Build: zig cc -target arm-linux-musleabihf -static -O2 auweb.c -o auweb
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define REQ_MAX 8192
#define FILE_MAX (32L * 1024 * 1024)
#define PATH_MAX_LEN 256

static volatile sig_atomic_t stop;
static void on_signal(int s) { (void)s; stop = 1; }

static const char *mime(const char *p)
{
    const char *d = strrchr(p, '.');
    if (!d) return "application/octet-stream";
    static const char *map[][2] = {
        {".html", "text/html; charset=utf-8"}, {".htm", "text/html; charset=utf-8"},
        {".css", "text/css; charset=utf-8"}, {".js", "text/javascript; charset=utf-8"},
        {".txt", "text/plain; charset=utf-8"}, {".json", "application/json"},
        {".png", "image/png"}, {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"},
        {".webp", "image/webp"}, {".gif", "image/gif"}, {".svg", "image/svg+xml"},
        {".ico", "image/x-icon"}, {".woff2", "font/woff2"},
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (!strcasecmp(d, map[i][0])) return map[i][1];
    return "application/octet-stream";
}

static int send_all(int fd, const void *b, size_t n)
{
    const char *p = b;
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w > 0) { p += w; n -= (size_t)w; }
        else if (w < 0 && errno == EINTR) continue;
        else return -1;
    }
    return 0;
}

static const char SEC_HEADERS[] =
    "X-Content-Type-Options: nosniff\r\n"
    "X-Frame-Options: DENY\r\n"
    "Referrer-Policy: no-referrer\r\n"
    /* script-src/connect-src allow Cloudflare Web Analytics, which Cloudflare injects into proxied pages. */
    "Content-Security-Policy: default-src 'self'; img-src 'self' data:; style-src 'self' 'unsafe-inline'; "
    "script-src 'self' https://static.cloudflareinsights.com; connect-src 'self' https://cloudflareinsights.com; "
    "base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n"
    "Server: auweb\r\n"
    "Connection: close\r\n";

static int reply_error(int fd, int code, const char *text, int head)
{
    char body[128], hdr[1024];
    int bl = snprintf(body, sizeof body, "%d %s\n", code, text);
    int hl = snprintf(hdr, sizeof hdr, "HTTP/1.1 %d %s\r\nContent-Type: text/plain; charset=utf-8\r\n"
                      "Content-Length: %d\r\n%s%s\r\n", code, text, bl, SEC_HEADERS,
                      code == 405 ? "Allow: GET, HEAD\r\n" : "");
    if (send_all(fd, hdr, (size_t)hl)) return -1;
    return head ? 0 : send_all(fd, body, (size_t)bl);
}

/* Validate and open a request path below rootfd. Returns an fd or -errno-ish code. */
static int open_path(int rootfd, const char *path, char *shown, size_t shown_cap)
{
    char rel[PATH_MAX_LEN + 16];
    size_t n = strlen(path);
    if (n == 0 || path[0] != '/' || n > PATH_MAX_LEN) return -400;
    for (size_t i = 0; i < n; i++) {
        char c = path[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-' || c == '/')) return -404;
    }
    if (strstr(path, "//")) return -404;
    snprintf(rel, sizeof rel, "%s%s", path + 1, path[n - 1] == '/' ? "index.html" : "");
    snprintf(shown, shown_cap, "/%s", rel);
    int dir = dup(rootfd);
    if (dir < 0) return -500;
    char *save = NULL, *part = strtok_r(rel, "/", &save);
    while (part) {
        char *next = strtok_r(NULL, "/", &save);
        if (part[0] == '.') { close(dir); return -404; } /* "..", ".", hidden */
        int fl = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | (next ? O_DIRECTORY : 0);
        int fd = openat(dir, part, fl);
        close(dir);
        if (fd < 0) return -404;
        dir = fd;
        part = next;
    }
    struct stat st;
    if (fstat(dir, &st)) { close(dir); return -500; }
    if (S_ISDIR(st.st_mode)) {
        int fd = openat(dir, "index.html", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        close(dir);
        if (fd < 0) return -404;
        dir = fd;
        size_t l = strlen(shown);
        snprintf(shown + l, shown_cap - l, "/index.html");
        if (fstat(dir, &st)) { close(dir); return -500; }
    }
    if (!S_ISREG(st.st_mode)) { close(dir); return -404; }
    if (st.st_size > FILE_MAX) { close(dir); return -403; }
    return dir;
}

static void serve(int c, int rootfd, const char *peer)
{
    char req[REQ_MAX + 1];
    size_t used = 0;
    while (used < REQ_MAX) {
        ssize_t r = recv(c, req + used, REQ_MAX - used, 0);
        if (r <= 0) return;
        used += (size_t)r;
        req[used] = 0;
        if (strstr(req, "\r\n\r\n") || strstr(req, "\n\n")) break;
    }
    req[used] = 0;
    if (!strstr(req, "\r\n\r\n") && !strstr(req, "\n\n")) {
        reply_error(c, 431, "Request Header Fields Too Large", 0); printf("%s - 431\n", peer); return;
    }
    char *eol = strpbrk(req, "\r\n");
    *eol = 0;
    char *sp = strchr(req, ' ');
    if (sp && strcspn(sp + 1, " ") > PATH_MAX_LEN) {
        reply_error(c, 414, "URI Too Long", 0); printf("%s - 414\n", peer); return;
    }
    char method[8], target[PATH_MAX_LEN + 2], version[16];
    if (sscanf(req, "%7s %257s %15s", method, target, version) != 3 || strncmp(version, "HTTP/1.", 7)) {
        reply_error(c, 400, "Bad Request", 0); printf("%s - 400\n", peer); return;
    }
    int head = !strcmp(method, "HEAD");
    if (!head && strcmp(method, "GET")) {
        reply_error(c, 405, "Method Not Allowed", 0); printf("%s %s - 405\n", peer, method); return;
    }
    if (strlen(target) > PATH_MAX_LEN) { reply_error(c, 414, "URI Too Long", head); printf("%s - 414\n", peer); return; }
    char *q = strpbrk(target, "?#");
    if (q) *q = 0;
    char shown[PATH_MAX_LEN + 32] = "";
    int fd = open_path(rootfd, target, shown, sizeof shown);
    if (fd < 0) {
        int code = -fd;
        reply_error(c, code, code == 400 ? "Bad Request" : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : "Internal Server Error", head);
        printf("%s %s %s %d\n", peer, method, target, code);
        return;
    }
    struct stat st;
    fstat(fd, &st);
    char hdr[1024];
    int hl = snprintf(hdr, sizeof hdr, "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %lld\r\n"
                      "Cache-Control: public, max-age=300\r\n%s\r\n", mime(shown), (long long)st.st_size, SEC_HEADERS);
    long long sent = 0;
    if (!send_all(c, hdr, (size_t)hl) && !head) {
        char buf[16384];
        for (;;) {
            ssize_t r = read(fd, buf, sizeof buf);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0 || send_all(c, buf, (size_t)r)) break;
            sent += r;
        }
    }
    close(fd);
    printf("%s %s %s 200 %lld\n", peer, method, shown, sent);
}

int main(int argc, char **argv)
{
    const char *root = NULL, *bind_addr = "0.0.0.0";
    int port = 8080;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--bind") && i + 1 < argc) bind_addr = argv[++i];
        else if (!strcmp(argv[i], "--version")) { puts("auweb 0.1.1"); return 0; }
        else { fprintf(stderr, "usage: auweb --root DIR [--port N] [--bind ADDR]\n"); return 2; }
    }
    if (!root || port < 1 || port > 65535) { fprintf(stderr, "usage: auweb --root DIR [--port N] [--bind ADDR]\n"); return 2; }
    int rootfd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (rootfd < 0) { perror("auweb: root"); return 2; }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL); sigaction(SIGHUP, &sa, NULL);

    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, bind_addr, &a.sin_addr) != 1) { fprintf(stderr, "auweb: bad --bind\n"); return 2; }
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 16)) { perror("auweb: listen"); return 3; }
    printf("AUWEB listening %s:%d root=%s\n", bind_addr, port, root);
    while (!stop) {
        struct sockaddr_in pa;
        socklen_t pl = sizeof pa;
        int c = accept4(s, (struct sockaddr *)&pa, &pl, SOCK_CLOEXEC);
        if (c < 0) { if (errno == EINTR) continue; if (errno == EMFILE || errno == ENFILE) sleep(1); continue; }
        struct timeval tv = {5, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        char peer[INET_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET, &pa.sin_addr, peer, sizeof peer);
        serve(c, rootfd, peer);
        shutdown(c, SHUT_WR);
        close(c);
    }
    printf("AUWEB stopped\n");
    return 0;
}
