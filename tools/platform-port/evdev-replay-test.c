/*
 * evdev-replay-test.c — offline tests for the old-kernel evdev decoder.
 *
 * Verifies the 16-byte ARM32/Linux-4.1 wire record, chunked and split feeds,
 * press/release/repeat state, orphan events, out-of-range key codes, pipe
 * short reads, EOF disconnect handling and poll() EINTR recovery.
 *
 * Usage: evdev-replay-test [fixture-dir]
 * Default fixture dir: tools/platform-port/fixtures
 */
#define _POSIX_C_SOURCE 200809L
#include "tvui-evdev.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>

static int failures;

static void check(const char *name, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

struct collected {
    struct tvui_evdev_event keys[64];
    size_t nkeys;
    size_t events;
    size_t syn;
    size_t msc;
};

static void collect(void *ctx, const struct tvui_evdev_event *ev)
{
    struct collected *c = (struct collected *)ctx;
    c->events++;
    if (ev->type == TVUI_EV_KEY && c->nkeys < sizeof c->keys / sizeof c->keys[0])
        c->keys[c->nkeys++] = *ev;
    if (ev->type == TVUI_EV_SYN) c->syn++;
    if (ev->type == TVUI_EV_MSC) c->msc++;
}

static unsigned char *load_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0 || n > (1 << 20) || (n % TVUI_EVDEV_WIRE_SIZE) != 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    unsigned char *p = (unsigned char *)malloc((size_t)n ? (size_t)n : 1);
    if (!p) { fclose(f); return NULL; }
    if (n && fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return p;
}

static void feed_chunked(struct tvui_evdev_stream *s, const unsigned char *data,
                         size_t len, struct collected *c)
{
    static const size_t sizes[] = { 1, 2, 3, 5, 7, 11, 13, 16, 32 };
    size_t off = 0, i = 0;
    while (off < len) {
        size_t take = sizes[i++ % (sizeof sizes / sizeof sizes[0])];
        if (take > len - off)
            take = len - off;
        tvui_evdev_stream_feed(s, data + off, take, collect, c);
        off += take;
    }
}

struct key_expect {
    uint16_t code;
    int32_t value;
    uint8_t pressed;
    uint8_t repeat;
    uint8_t orphan;
};

static int compare_keys(const struct collected *c, const struct key_expect *exp,
                        size_t count, const char *label)
{
    if (c->nkeys != count) {
        printf("  %s: got %zu key events, expected %zu\n", label, c->nkeys, count);
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        if (c->keys[i].code != exp[i].code || c->keys[i].value != exp[i].value ||
            c->keys[i].pressed != exp[i].pressed ||
            c->keys[i].repeat != exp[i].repeat ||
            c->keys[i].orphan != exp[i].orphan) {
            printf("  %s: key %zu got code=%u value=%d pressed=%u repeat=%u orphan=%u\n",
                   label, i, c->keys[i].code, c->keys[i].value,
                   c->keys[i].pressed, c->keys[i].repeat, c->keys[i].orphan);
            return 0;
        }
    }
    return 1;
}

static void test_layout(void)
{
    printf("WIRE size=%zu sec=%zu usec=%zu type=%zu code=%zu value=%zu\n",
           sizeof(struct tvui_evdev_wire_event),
           offsetof(struct tvui_evdev_wire_event, sec),
           offsetof(struct tvui_evdev_wire_event, usec),
           offsetof(struct tvui_evdev_wire_event, type),
           offsetof(struct tvui_evdev_wire_event, code),
           offsetof(struct tvui_evdev_wire_event, value));
    check("wire-size-16", sizeof(struct tvui_evdev_wire_event) == 16);
    check("wire-offsets", offsetof(struct tvui_evdev_wire_event, type) == 8 &&
                          offsetof(struct tvui_evdev_wire_event, code) == 10 &&
                          offsetof(struct tvui_evdev_wire_event, value) == 12);
    check("key-name-left", tvui_evdev_key_name(105) &&
                           strcmp(tvui_evdev_key_name(105), "LEFT") == 0);
    check("key-name-unknown", tvui_evdev_key_name(999) == NULL);
}

static void test_remote(const unsigned char *data, size_t len)
{
    struct tvui_evdev_stream s;
    struct collected c;
    memset(&c, 0, sizeof c);
    tvui_evdev_stream_init(&s, 3);

    /* 15 bytes must not decode; the 16th completes the first record. */
    check("partial-15-no-event", tvui_evdev_stream_feed(&s, data, 15, collect, &c) == 0 &&
                                 c.events == 0 && s.partial_len == 15);
    check("partial-16-one-event", tvui_evdev_stream_feed(&s, data + 15, 1, collect, &c) == 0 &&
                                  c.events == 1 && s.partial_len == 0);

    memset(&c, 0, sizeof c);
    tvui_evdev_stream_init(&s, 3);
    feed_chunked(&s, data, len, &c);
    check("remote-record-count", c.events == len / 16);
    check("remote-syn-count", c.syn == 13);
    check("remote-msc-count", c.msc == 2);
    check("remote-seq-first-key", c.nkeys && c.keys[0].seq == 1); /* MSC scan is seq 0 */
    check("remote-device", c.nkeys && c.keys[0].device == 3);
    check("remote-timestamp", c.nkeys && c.keys[0].sec == 1000 && c.keys[0].usec == 1);

    static const struct key_expect exp[] = {
        { 105, 1, 1, 0, 0 }, { 105, 0, 0, 0, 0 },
        { 106, 1, 1, 0, 0 }, { 106, 2, 1, 1, 0 }, { 106, 0, 0, 0, 0 },
        { 28, 1, 1, 0, 0 }, { 28, 0, 0, 0, 0 },
        { 172, 1, 1, 0, 0 }, { 172, 0, 0, 0, 0 },
        { 116, 1, 1, 0, 0 }, { 116, 0, 0, 0, 0 },
        { 158, 1, 1, 0, 0 }, { 158, 0, 0, 0, 0 },
    };
    check("remote-key-sequence", compare_keys(&c, exp, sizeof exp / sizeof exp[0], "remote"));
}

static void test_orphan(const unsigned char *data, size_t len)
{
    struct tvui_evdev_stream s;
    struct collected c;
    memset(&c, 0, sizeof c);
    tvui_evdev_stream_init(&s, 7);
    feed_chunked(&s, data, len, &c);
    check("orphan-record-count", c.events == len / 16);
    static const struct key_expect exp[] = {
        { 105, 0, 0, 0, 1 },
        { 106, 2, 0, 1, 1 },
        { 767, 1, 1, 0, 0 }, { 767, 0, 0, 0, 0 }, { 767, 2, 0, 1, 1 },
        { 900, 1, 1, 0, 0 }, { 900, 0, 0, 0, 1 },
    };
    check("orphan-key-sequence", compare_keys(&c, exp, sizeof exp / sizeof exp[0], "orphan"));
}

static void test_pipe(const unsigned char *data, size_t len)
{
    int p[2];
    if (pipe(p) != 0) {
        check("pipe-create", 0);
        return;
    }
    struct tvui_evdev_set set;
    tvui_evdev_set_init(&set);
    check("pipe-add", tvui_evdev_add_fd(&set, p[0], "pipe") == 0);
    check("pipe-label", strcmp(set.devices[0].name, "pipe") == 0);

    struct collected c;
    memset(&c, 0, sizeof c);
    ssize_t w = 0;
    w += write(p[1], data, 8);
    check("pipe-write-partial", w == 8);
    check("pipe-poll-partial", tvui_evdev_poll(&set, 0, collect, &c) == 0 && c.events == 0);
    w = write(p[1], data + 8, 8);
    check("pipe-write-complete", w == 8);
    check("pipe-first-record", tvui_evdev_poll(&set, 100, collect, &c) == 0 && c.events == 1);
    w = write(p[1], data + 16, len - 16);
    check("pipe-write-rest", w == (ssize_t)(len - 16));

    int guard = 20;
    while (c.events < (size_t)(len / 16) && guard-- > 0) {
        if (tvui_evdev_poll(&set, 100, collect, &c) != 0)
            break;
    }
    check("pipe-all-records", c.events == len / 16);
    check("pipe-set-events", set.events == len / 16);

    close(p[1]);
    tvui_evdev_poll(&set, 100, collect, &c);
    check("pipe-eof-dead", set.devices[0].dead == 1);
    check("pipe-disconnect-count", set.disconnects >= 1);
    tvui_evdev_close(&set);
}

static volatile sig_atomic_t g_alarm;

static void alarm_handler(int sig)
{
    (void)sig;
    g_alarm = 1;
}

static void test_eintr(void)
{
    int p[2];
    if (pipe(p) != 0) {
        check("eintr-pipe", 0);
        return;
    }
    struct tvui_evdev_set set;
    tvui_evdev_set_init(&set);
    check("eintr-add", tvui_evdev_add_fd(&set, p[0], "eintr") == 0);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = alarm_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    struct sigaction old;
    if (sigaction(SIGALRM, &sa, &old) != 0) {
        check("eintr-sigaction", 0);
        close(p[1]);
        tvui_evdev_close(&set);
        return;
    }
    g_alarm = 0;
    alarm(1);
    int rc = tvui_evdev_poll(&set, 2000, NULL, NULL);
    alarm(0);
    sigaction(SIGALRM, &old, NULL);
    check("eintr-poll-returns-zero", rc == 0 && g_alarm == 1);
    close(p[1]);
    tvui_evdev_close(&set);
}

static void test_remote_filter(void)
{
    struct tvui_evdev_device d;
    memset(&d, 0, sizeof d);
    snprintf(d.name, sizeof d.name, "wt61p807 rc device");
    check("filter-wt61p807", tvui_evdev_is_remote(&d) == 1);
    snprintf(d.name, sizeof d.name, "MCE IR Keyboard/Mouse (sdp-mcirb)");
    check("filter-mce-ir", tvui_evdev_is_remote(&d) == 1);
    snprintf(d.name, sizeof d.name, "Smart Control 2016");
    check("filter-smart-control", tvui_evdev_is_remote(&d) == 1);
    snprintf(d.name, sizeof d.name, "Remote-Input(Keyboard)");
    check("filter-remote-input", tvui_evdev_is_remote(&d) == 1);
    snprintf(d.name, sizeof d.name, "Virtual Gamepad");
    check("filter-virtual-gamepad", tvui_evdev_is_remote(&d) == 0);
    snprintf(d.name, sizeof d.name, "AUTO_MODE_DEVICE");
    check("filter-auto-mode", tvui_evdev_is_remote(&d) == 0);
    snprintf(d.name, sizeof d.name, "voice_app_keyboard");
    check("filter-voice-app", tvui_evdev_is_remote(&d) == 0);
    snprintf(d.name, sizeof d.name, "CURSORMGR_POINTER");
    check("filter-cursor", tvui_evdev_is_remote(&d) == 0);
}

static void test_cap_and_filter(void)
{
    int p[2];
    if (pipe(p) != 0) {
        check("cap-pipe", 0);
        return;
    }
    struct tvui_evdev_set set;
    tvui_evdev_set_init(&set);
    check("cap-add", tvui_evdev_add_fd(&set, p[0], "wt61p807 cap") == 0);

    unsigned char buf[TVUI_EVDEV_WIRE_SIZE * 300];
    memset(buf, 0, sizeof buf);
    for (size_t i = 0; i < 300; i++) {
        struct tvui_evdev_wire_event ev;
        ev.sec = 1;
        ev.usec = (uint32_t)i;
        ev.type = TVUI_EV_SYN;
        ev.code = 0;
        ev.value = 0;
        memcpy(buf + i * TVUI_EVDEV_WIRE_SIZE, &ev, sizeof ev);
    }
    ssize_t w = write(p[1], buf, sizeof buf);
    check("cap-write", w == (ssize_t)sizeof buf);

    struct collected c;
    memset(&c, 0, sizeof c);
    check("cap-first-poll", tvui_evdev_poll(&set, 100, collect, &c) == 0 &&
                            c.events == TVUI_EVDEV_MAX_EVENTS_PER_POLL);
    /* With a 64-record read batch the cap is reached on a batch boundary, so
     * the remaining records stay in the pipe for the next poll; nothing is
     * dropped. set.dropped only rises if a batch crosses the cap. */
    check("cap-deferred-not-dropped", set.dropped == 0);
    check("cap-second-poll", tvui_evdev_poll(&set, 100, collect, &c) == 0 &&
                             c.events == 300);
    close(p[1]);
    tvui_evdev_poll(&set, 100, collect, &c);
    check("cap-eof", set.devices[0].dead == 1);
    tvui_evdev_close(&set);

    int q[2];
    if (pipe(q) != 0) {
        check("filter-pipe", 0);
        return;
    }
    struct tvui_evdev_set fset;
    tvui_evdev_set_init(&fset);
    check("filter-remote-add", tvui_evdev_add_fd(&fset, q[0], "wt61p807 rc") == 0);
    check("filter-virtual-kept", tvui_evdev_keep_remotes(&fset) == 1);
    tvui_evdev_close(&fset);
    close(q[1]);

    int r[2];
    if (pipe(r) != 0) {
        check("filter-drop-pipe", 0);
        return;
    }
    struct tvui_evdev_set dset;
    tvui_evdev_set_init(&dset);
    check("filter-mixed-add", tvui_evdev_add_fd(&dset, r[0], "Virtual Gamepad") == 0);
    check("filter-mixed-kept", tvui_evdev_keep_remotes(&dset) == 0);
    check("filter-mixed-dead", dset.devices[0].dead == 1);
    tvui_evdev_close(&dset);
    close(r[1]);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tools/platform-port/fixtures";
    char path[512];
    size_t remote_len = 0, orphan_len = 0;

    test_layout();

    snprintf(path, sizeof path, "%s/remote-old-kernel.events", dir);
    unsigned char *remote = load_file(path, &remote_len);
    if (!remote) {
        fprintf(stderr, "cannot load %s\n", path);
        return 2;
    }
    test_remote(remote, remote_len);

    snprintf(path, sizeof path, "%s/orphan-and-bounds.events", dir);
    unsigned char *orphan = load_file(path, &orphan_len);
    if (!orphan) {
        fprintf(stderr, "cannot load %s\n", path);
        free(remote);
        return 2;
    }
    test_orphan(orphan, orphan_len);
    test_remote_filter();

    test_pipe(remote, remote_len);
    test_eintr();
    test_cap_and_filter();

    struct tvui_evdev_set discovered;
    tvui_evdev_set_init(&discovered);
    int n = tvui_evdev_discover(&discovered);
    printf("DISCOVER %d (0 is expected on hosts without /dev/input)\n", n);
    tvui_evdev_close(&discovered);

    free(remote);
    free(orphan);
    printf("RESULT %s failures=%d\n",
           failures == 0 ? "EVDEV_REPLAY_OK" : "EVDEV_REPLAY_FAILED", failures);
    return failures == 0 ? 0 : 1;
}
