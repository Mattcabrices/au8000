/*
 * tvui-evdev.c — passive evdev reader for the AU8000. See tvui-evdev.h.
 */
#include "tvui-evdev.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>

/* Exact Linux evdev ioctl encodings (include/uapi/linux/input.h). */
#define TVUI_EVIOCGNAME(len) _IOC(_IOC_READ, 'E', 0x06, (len))
#define TVUI_EVIOCGPHYS(len) _IOC(_IOC_READ, 'E', 0x07, (len))
#define TVUI_EVIOCGBIT(ev, len) _IOC(_IOC_READ, 'E', 0x20 + (ev), (len))

static void copy_label(char *dst, size_t cap, const char *src)
{
    if (!cap) return;
    snprintf(dst, cap, "%s", src ? src : "");
}

static void query_device(struct tvui_evdev_device *d, const char *label)
{
    char name[128];
    char phys[64];
    memset(name, 0, sizeof name);
    memset(phys, 0, sizeof phys);
    if (ioctl(d->fd, TVUI_EVIOCGNAME(sizeof name), name) >= 0) {
        name[sizeof name - 1] = '\0';
        copy_label(d->name, sizeof d->name, name);
    } else {
        copy_label(d->name, sizeof d->name, label);
    }
    if (ioctl(d->fd, TVUI_EVIOCGPHYS(sizeof phys), phys) >= 0) {
        phys[sizeof phys - 1] = '\0';
        copy_label(d->phys, sizeof d->phys, phys);
    }
    memset(d->ev_bits, 0, sizeof d->ev_bits);
    memset(d->key_bits, 0, sizeof d->key_bits);
    if (ioctl(d->fd, TVUI_EVIOCGBIT(0, sizeof d->ev_bits), d->ev_bits) < 0)
        memset(d->ev_bits, 0, sizeof d->ev_bits);
    if (ioctl(d->fd, TVUI_EVIOCGBIT(TVUI_EV_KEY, sizeof d->key_bits), d->key_bits) < 0)
        memset(d->key_bits, 0, sizeof d->key_bits);
}

void tvui_evdev_stream_init(struct tvui_evdev_stream *s, uint32_t device)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->device = device;
}

static void decode_event(struct tvui_evdev_stream *s,
                         const struct tvui_evdev_wire_event *w,
                         tvui_evdev_emit_fn emit, void *ctx)
{
    struct tvui_evdev_event ev;
    memset(&ev, 0, sizeof ev);
    ev.seq = s->seq++;
    ev.device = s->device;
    ev.sec = w->sec;
    ev.usec = w->usec;
    ev.type = w->type;
    ev.code = w->code;
    ev.value = w->value;

    if (w->type == TVUI_EV_SYN && w->code == 3) {
        memset(s->key_state, 0, sizeof s->key_state);
        s->desynchronized = 1;
    } else if (w->type == TVUI_EV_SYN && w->code == 0) {
        s->desynchronized = 0;
    }
    if (w->type == TVUI_EV_KEY && s->desynchronized) {
        ev.orphan = 1;
    } else if (w->type == TVUI_EV_KEY) {
        ev.repeat = w->value == 2;
        if (w->code < TVUI_EVDEV_MAX_KEYS) {
            uint8_t *byte = &s->key_state[w->code >> 3];
            uint8_t mask = (uint8_t)(1u << (w->code & 7u));
            int was = (*byte & mask) != 0;
            if (w->value == 1) {
                *byte |= mask;
                ev.pressed = 1;
            } else if (w->value == 0) {
                *byte &= (uint8_t)~mask;
                ev.pressed = 0;
                ev.orphan = !was;
            } else if (w->value == 2) {
                ev.pressed = was ? 1 : 0;
                ev.orphan = was ? 0 : 1;
            } else {
                ev.pressed = was ? 1 : 0;
                ev.orphan = 1;
            }
        } else {
            ev.pressed = w->value == 1;
            ev.orphan = w->value != 1;
        }
    }

    s->decoded++;
    if (emit)
        emit(ctx, &ev);
}

int tvui_evdev_stream_feed(struct tvui_evdev_stream *s, const void *data, size_t len,
                           tvui_evdev_emit_fn emit, void *ctx)
{
    if (!s || (!data && len))
        return -EINVAL;
    const unsigned char *p = (const unsigned char *)data;
    while (len) {
        size_t need = sizeof s->partial - s->partial_len;
        size_t take = len < need ? len : need;
        memcpy(s->partial + s->partial_len, p, take);
        s->partial_len += take;
        p += take;
        len -= take;
        if (s->partial_len < sizeof s->partial)
            break;
        struct tvui_evdev_wire_event w;
        memcpy(&w, s->partial, sizeof w);
        s->partial_len = 0;
        decode_event(s, &w, emit, ctx);
    }
    return 0;
}

int tvui_evdev_set_init(struct tvui_evdev_set *set)
{
    if (!set) return -EINVAL;
    memset(set, 0, sizeof *set);
    return 0;
}

int tvui_evdev_add_fd(struct tvui_evdev_set *set, int fd, const char *label)
{
    if (!set || fd < 0) return -EINVAL;
    if (set->count >= TVUI_EVDEV_MAX_DEVICES) return -ENOSPC;
    struct tvui_evdev_device *d = &set->devices[set->count];
    memset(d, 0, sizeof *d);
    d->fd = fd;
    d->index = (uint32_t)set->count;
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    copy_label(d->path, sizeof d->path, label ? label : "fd");
    copy_label(d->name, sizeof d->name, label);
    query_device(d, label);
    tvui_evdev_stream_init(&d->stream, d->index);
    set->count++;
    return 0;
}

int tvui_evdev_open_path(struct tvui_evdev_set *set, const char *path)
{
    if (!set || !path || !*path) return -EINVAL;
    int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = open(path, flags);
    if (fd < 0)
        return -errno;
    int rc = tvui_evdev_add_fd(set, fd, path);
    if (rc)
        close(fd);
    return rc;
}

int tvui_evdev_discover(struct tvui_evdev_set *set)
{
    if (!set) return -EINVAL;
    int added = 0;
    for (int i = 0; i < 64 && set->count < TVUI_EVDEV_MAX_DEVICES; i++) {
        char path[64];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_CLOEXEC
        flags |= O_CLOEXEC;
#endif
        int fd = open(path, flags);
        if (fd < 0)
            continue;
        if (tvui_evdev_add_fd(set, fd, path) == 0)
            added++;
        else
            close(fd);
    }
    return added;
}

struct poll_ctx {
    tvui_evdev_emit_fn emit;
    void *ctx;
    uint64_t emitted;
    uint64_t dropped;
};

static void poll_emit(void *v, const struct tvui_evdev_event *ev)
{
    struct poll_ctx *pc = (struct poll_ctx *)v;
    if (pc->emitted >= TVUI_EVDEV_MAX_EVENTS_PER_POLL) {
        pc->dropped++;
        return;
    }
    pc->emitted++;
    if (pc->emit)
        pc->emit(pc->ctx, ev);
}

static void mark_dead(struct tvui_evdev_device *d)
{
    if (d->fd >= 0) {
        close(d->fd);
        d->fd = -1;
    }
    d->dead = 1;
}

static void drain_device(struct tvui_evdev_set *set, struct tvui_evdev_device *d,
                         struct poll_ctx *pc)
{
    unsigned char buf[TVUI_EVDEV_WIRE_SIZE * TVUI_EVDEV_READ_BATCH];
    int rounds = 0;
    while (rounds++ < 8 && !d->dead) {
        uint64_t before = d->stream.decoded;
        uint64_t dropped_before = pc->dropped;
        ssize_t n = -1;
        for (int attempt = 0; attempt < 8; attempt++) {
            n = read(d->fd, buf, sizeof buf);
            if (n >= 0 || errno != EINTR)
                break;
        }
        if (n > 0) {
            tvui_evdev_stream_feed(&d->stream, buf, (size_t)n, poll_emit, pc);
            set->events += d->stream.decoded - before;
            set->dropped += pc->dropped - dropped_before;
            if (pc->emitted >= TVUI_EVDEV_MAX_EVENTS_PER_POLL)
                return;
            continue;
        }
        if (n == 0) {
            set->disconnects++;
            mark_dead(d);
            return;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return;
        if (errno == EINTR)
            return; /* repeated interruptions; leave the device for the next poll */
        set->read_errors++;
        mark_dead(d);
        return;
    }
}

int tvui_evdev_poll(struct tvui_evdev_set *set, int timeout_ms,
                    tvui_evdev_emit_fn emit, void *ctx)
{
    if (!set) return -EINVAL;
    if (timeout_ms < 0) timeout_ms = 0; /* bounded polling only */
    struct pollfd pfds[TVUI_EVDEV_MAX_DEVICES];
    int map[TVUI_EVDEV_MAX_DEVICES];
    nfds_t nfds = 0;
    for (size_t i = 0; i < set->count; i++) {
        struct tvui_evdev_device *d = &set->devices[i];
        if (d->dead || d->fd < 0)
            continue;
        pfds[nfds].fd = d->fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        map[nfds] = (int)i;
        nfds++;
    }
    if (!nfds)
        return 0;
    int rc = poll(pfds, nfds, timeout_ms);
    if (rc < 0) {
        if (errno == EINTR)
            return 0;
        return -errno;
    }
    if (rc == 0)
        return 0;

    struct poll_ctx pc;
    memset(&pc, 0, sizeof pc);
    pc.emit = emit;
    pc.ctx = ctx;
    for (nfds_t i = 0; i < nfds; i++) {
        struct tvui_evdev_device *d = &set->devices[map[i]];
        if (pfds[i].revents & POLLIN)
            drain_device(set, d, &pc);
        else if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            set->disconnects++;
            mark_dead(d);
        }
        if (pc.emitted >= TVUI_EVDEV_MAX_EVENTS_PER_POLL)
            break;
    }
    return 0;
}

int tvui_evdev_live_count(const struct tvui_evdev_set *set)
{
    if (!set) return 0;
    int live=0;
    for (size_t i=0;i<set->count;i++)
        if (set->devices[i].fd>=0 && !set->devices[i].dead) live++;
    return live;
}

void tvui_evdev_close(struct tvui_evdev_set *set)
{
    if (!set) return;
    int saved = errno;
    for (size_t i = 0; i < set->count; i++) {
        struct tvui_evdev_device *d = &set->devices[i];
        if (d->fd >= 0)
            close(d->fd);
        d->fd = -1;
        d->dead = 1;
    }
    set->count = 0;
    errno = saved;
}

const char *tvui_evdev_key_name(uint16_t code)
{
    static const char *const digits[] = {
        "1", "2", "3", "4", "5", "6", "7", "8", "9", "0"
    };
    if (code >= 2 && code <= 11)
        return digits[code - 2];
    switch (code) {
    case 1: return "ESC";
    case 14: return "BACKSPACE";
    case 15: return "TAB";
    case 28: return "ENTER";
    case 96: return "KPENTER";
    case 102: return "HOME";
    case 103: return "UP";
    case 105: return "LEFT";
    case 106: return "RIGHT";
    case 108: return "DOWN";
    case 113: return "MUTE";
    case 114: return "VOLDOWN";
    case 115: return "VOLUP";
    case 116: return "POWER";
    case 119: return "PAUSE";
    case 128: return "STOP";
    case 139: return "MENU";
    case 158: return "BACK";
    case 163: return "NEXT";
    case 164: return "PLAYPAUSE";
    case 165: return "PREVIOUS";
    case 172: return "HOMEPAGE";
    case 174: return "EXIT";
    default: return NULL;
    }
}

int tvui_evdev_is_remote(const struct tvui_evdev_device *d)
{
    static const char *const keywords[] = {
        "wt61p807", "Smart Control", "MCE IR", "Remote-Input", "sdp-mcirb"
    };
    if (!d) return 0;
    for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++) {
        if (strstr(d->name, keywords[i]) || strstr(d->phys, keywords[i]))
            return 1;
    }
    return 0;
}

int tvui_evdev_keep_remotes(struct tvui_evdev_set *set)
{
    if (!set) return -EINVAL;
    int kept = 0;
    for (size_t i = 0; i < set->count; i++) {
        struct tvui_evdev_device *d = &set->devices[i];
        if (d->dead || d->fd < 0)
            continue;
        if (tvui_evdev_is_remote(d)) {
            kept++;
        } else {
            close(d->fd);
            d->fd = -1;
            d->dead = 1;
        }
    }
    return kept;
}


int tvui_evdev_matches_captured_remote(const struct tvui_evdev_device *d)
{
    if (!d || strcmp(d->name,"Smart Control 2016") || d->phys[0] ||
        !(d->ev_bits[TVUI_EV_KEY >> 3] & (1u << (TVUI_EV_KEY & 7)))) return 0;
    unsigned count=0;
    for (size_t i=0;i<sizeof d->key_bits;i++)
        for (unsigned b=0;b<8;b++) count+=(d->key_bits[i] >> b)&1u;
    if (count!=95) return 0;
    static const unsigned required[]={105,106,103,108,28};
    for (size_t i=0;i<sizeof required/sizeof required[0];i++)
        if (!(d->key_bits[required[i]>>3] & (1u<<(required[i]&7)))) return 0;
    return 1;
}
int tvui_evdev_select_captured_remote(struct tvui_evdev_set *set)
{
    if (!set) return 0;
    int selected=-1;
    for (size_t i=0;i<set->count;i++) {
        struct tvui_evdev_device *d=&set->devices[i];
        if (d->fd<0 || d->dead || !tvui_evdev_matches_captured_remote(d)) continue;
        if (selected>=0) return 0;
        selected=(int)i;
    }
    if (selected<0) return 0;
    for (size_t i=0;i<set->count;i++)
        if ((int)i!=selected) mark_dead(&set->devices[i]);
    return 1;
}
