/*
 * Isolate which tizen_policy call the compositor rejects.
 * Each step is followed by a sync; a wl_display.error event is printed with
 * its object, code and message instead of being swallowed.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <poll.h>

static int fd;
static uint32_t next_id = 2;
static uint32_t id_registry, id_cb;
static uint32_t name_compositor, name_shell, name_policy, name_seat;
static uint32_t id_compositor, id_shell, id_policy, id_seat, id_surface, id_shell_surface;
static int cb_pending;
static unsigned char rxbuf[8192];
static size_t rxhave;
static int failed;

struct msg { unsigned char b[256]; size_t o; uint16_t op; };

static void put32(unsigned char *b, size_t *o, uint32_t v) { memcpy(b + *o, &v, 4); *o += 4; }
static void put_str(unsigned char *b, size_t *o, const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    put32(b, o, n);
    memcpy(b + *o, s, n);
    *o += n;
    while (*o & 3u) b[(*o)++] = 0;
}
static void m_init(struct msg *m, uint32_t obj, uint16_t op)
{
    m->o = 0; m->op = op;
    put32(m->b, &m->o, obj);
    put32(m->b, &m->o, 0);
}
static void m_word(struct msg *m, uint32_t v) { put32(m->b, &m->o, v); }
static void m_str(struct msg *m, const char *s) { put_str(m->b, &m->o, s); }
static int m_send(struct msg *m)
{
    uint32_t word = ((uint32_t)m->o << 16) | m->op;
    memcpy(m->b + 4, &word, 4);
    size_t sent = 0;
    while (sent < m->o) {
        ssize_t n = send(fd, m->b + sent, m->o - sent, 0);
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}
static uint32_t rd32(const unsigned char *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static void handle(const unsigned char *msg, uint32_t size, uint32_t obj, uint32_t op)
{
    if (obj == 1 && op == 0) {
        uint32_t bad = rd32(msg + 8);
        uint32_t code = rd32(msg + 12);
        uint32_t slen = rd32(msg + 16);
        char text[256];
        uint32_t copy = slen < sizeof text ? slen : sizeof text - 1;
        if (20 + slen <= size) {
            memcpy(text, msg + 20, copy);
            text[copy] = 0;
        } else {
            strcpy(text, "(truncated)");
        }
        printf("DISPLAY ERROR object=%u code=%u message=%s\n", bad, code, text);
        fflush(stdout);
        failed = 1;
    } else if (obj == id_registry && op == 0 && size >= 20) {
        uint32_t name = rd32(msg + 8);
        uint32_t slen = rd32(msg + 12);
        uint32_t padded = (slen + 3) & ~3u;
        if (16 + padded + 4 > size) return;
        char iface[128];
        uint32_t copy = slen < sizeof iface ? slen : sizeof iface - 1;
        memcpy(iface, msg + 16, copy);
        iface[copy] = 0;
        if (!strcmp(iface, "wl_compositor")) name_compositor = name;
        else if (!strcmp(iface, "wl_shell")) name_shell = name;
        else if (!strcmp(iface, "tizen_policy")) name_policy = name;
        else if (!strcmp(iface, "wl_seat")) name_seat = name;
    } else if (obj == id_cb && op == 0) {
        cb_pending = 0;
    }
}

static int pump(int timeout_ms)
{
    while (!failed) {
        size_t off = 0;
        while (rxhave - off >= 8) {
            uint32_t obj = rd32(rxbuf + off);
            uint32_t word = rd32(rxbuf + off + 4);
            uint32_t size = word >> 16, op = word & 0xffff;
            if (size < 8 || off + size > rxhave) break;
            handle(rxbuf + off, size, obj, op);
            off += size;
        }
        if (off) { memmove(rxbuf, rxbuf + off, rxhave - off); rxhave -= off; }
        if (!cb_pending || failed) return failed ? -1 : 0;
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, timeout_ms) <= 0) return 0;
        ssize_t n = recv(fd, rxbuf + rxhave, sizeof rxbuf - rxhave, 0);
        if (n <= 0) return -1;
        rxhave += (size_t)n;
    }
    return -1;
}

static int sync_now(void)
{
    id_cb = next_id++;
    struct msg m;
    m_init(&m, 1, 0);
    m_word(&m, id_cb);
    if (m_send(&m)) { printf("send sync failed\n"); return -1; }
    cb_pending = 1;
    int guard = 100;
    while (cb_pending && !failed && guard-- > 0) {
        if (pump(200) < 0) break;
    }
    return failed ? -1 : (cb_pending ? -1 : 0);
}

int main(void)
{
    struct sockaddr_un sa;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strcpy(sa.sun_path, "/run/wayland-0");
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) { perror("connect"); return 2; }

    struct msg m;
    id_registry = next_id++;
    m_init(&m, 1, 1);
    m_word(&m, id_registry);
    if (m_send(&m) || sync_now()) { printf("registry failed\n"); return 3; }
    printf("names compositor=%u shell=%u seat=%u policy=%u\n",
           name_compositor, name_shell, name_seat, name_policy);
    fflush(stdout);
    if (!name_compositor || !name_shell || !name_policy) return 3;

    /* Allocate IDs only as each object is introduced on the wire. Sync
     * creates a callback too; reserving all bind IDs first leaves gaps. */
    struct { uint32_t global, *newid, ver; const char *iface; } binds[] = {
        { name_compositor, &id_compositor, 4, "wl_compositor" },
        { name_shell, &id_shell, 1, "wl_shell" },
        { name_seat, &id_seat, 4, "wl_seat" },
        { name_policy, &id_policy, 7, "tizen_policy" },
    };
    for (size_t i = 0; i < sizeof binds / sizeof binds[0]; i++) {
        *binds[i].newid = next_id++;
        m_init(&m, id_registry, 0);
        m_word(&m, binds[i].global);
        m_str(&m, binds[i].iface);
        m_word(&m, binds[i].ver);
        m_word(&m, *binds[i].newid);
        if (m_send(&m)) { printf("bind send failed at %s\n", binds[i].iface); return 5; }
        printf("bound %s v%u\n", binds[i].iface, binds[i].ver);
        fflush(stdout);
        if (sync_now()) { printf("bind sync failed at %s\n", binds[i].iface); return 5; }
    }

    id_surface = next_id++;
    m_init(&m, id_compositor, 0);
    m_word(&m, id_surface);
    if (m_send(&m) || sync_now()) { printf("create_surface failed\n"); return 5; }
    printf("surface created id=%u\n", id_surface);
    fflush(stdout);

    id_shell_surface = next_id++;
    m_init(&m, id_shell, 0);
    m_word(&m, id_shell_surface);
    m_word(&m, id_surface);
    if (m_send(&m) || sync_now()) { printf("shell surface failed\n"); return 5; }
    printf("shell surface created id=%u\n", id_shell_surface);
    fflush(stdout);

    m_init(&m, id_shell_surface, 5);
    m_word(&m, 0); m_word(&m, 0); m_word(&m, 0);
    if (m_send(&m) || sync_now()) { printf("set_fullscreen failed\n"); return 5; }
    printf("set_fullscreen sent\n");
    fflush(stdout);

    /* set_appid(pid, appid) — opcode 40 */
    m_init(&m, id_policy, 39);
    m_word(&m, (uint32_t)getpid());
    m_str(&m, "au8000.ui");
    if (m_send(&m)) { printf("set_appid send failed\n"); return 5; }
    printf("set_appid sent\n");
    fflush(stdout);
    if (sync_now()) { printf("set_appid rejected\n"); return 6; }

    /* set_type(surface, fullscreen=2) — opcode 10 */
    m_init(&m, id_policy, 10);
    m_word(&m, id_surface);
    m_word(&m, 2);
    if (m_send(&m)) { printf("set_type send failed\n"); return 5; }
    printf("set_type sent\n");
    fflush(stdout);
    if (sync_now()) { printf("set_type rejected\n"); return 6; }

    /* activate(surface) — opcode 2 */
    m_init(&m, id_policy, 2);
    m_word(&m, id_surface);
    if (m_send(&m)) { printf("activate send failed\n"); return 5; }
    printf("activate sent\n");
    fflush(stdout);
    if (sync_now()) { printf("activate rejected\n"); return 6; }

    printf("RESULT all accepted\n");
    close(fd);
    return 0;
}
