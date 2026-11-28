/*
 * tvui-evdev.h — passive evdev reader for the Samsung AU8000 (Linux 4.1, ARM32).
 *
 * The running kernel writes the old 32-bit `struct input_event` wire format:
 * two 32-bit timeval words, u16 type, u16 code, s32 value — 16 bytes total.
 * Modern libc headers define `struct input_event` with a 64-bit time_t
 * (24 bytes on x86_64), so this header defines the wire record explicitly and
 * never uses the libc struct. Static asserts pin size and offsets.
 *
 * The adapter only opens/read()s devices. It never calls EVIOCGRAB and never
 * injects events. Callers can therefore run it alongside enlightenment; the
 * optional direct-input mode in the UI must ignore Wayland key events while
 * this backend is active to avoid duplicate actions.
 *
 * No <linux/input.h> dependency: the three ioctl numbers used are defined
 * exactly as in Linux include/uapi/linux/input.h (EVIOCGNAME 0x06,
 * EVIOCGPHYS 0x07, EVIOCGBIT(ev) 0x20+ev).
 */
#ifndef TVUI_EVDEV_H
#define TVUI_EVDEV_H

#include <stddef.h>
#include <stdint.h>

#define TVUI_EVDEV_MAX_DEVICES 32
#define TVUI_EVDEV_MAX_KEYS 768          /* KEY_MAX (0x2ff) + 1 */
#define TVUI_EVDEV_KEY_BYTES (TVUI_EVDEV_MAX_KEYS / 8)
#define TVUI_EVDEV_EV_BYTES 4            /* EV_MAX (0x1f) bits */
#define TVUI_EVDEV_WIRE_SIZE 16
#define TVUI_EVDEV_READ_BATCH 64         /* wire records per read() */
#define TVUI_EVDEV_MAX_EVENTS_PER_POLL 256

#define TVUI_EV_SYN 0x00
#define TVUI_EV_KEY 0x01
#define TVUI_EV_REL 0x02
#define TVUI_EV_ABS 0x03
#define TVUI_EV_MSC 0x04
#define TVUI_EV_REP 0x14

/* Old-kernel wire record. Packed so no host padding can change the ABI. */
struct tvui_evdev_wire_event {
    uint32_t sec;
    uint32_t usec;
    uint16_t type;
    uint16_t code;
    int32_t value;
} __attribute__((packed));

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct tvui_evdev_wire_event) == TVUI_EVDEV_WIRE_SIZE,
               "old-kernel input_event must be 16 bytes");
_Static_assert(offsetof(struct tvui_evdev_wire_event, sec) == 0, "sec offset");
_Static_assert(offsetof(struct tvui_evdev_wire_event, usec) == 4, "usec offset");
_Static_assert(offsetof(struct tvui_evdev_wire_event, type) == 8, "type offset");
_Static_assert(offsetof(struct tvui_evdev_wire_event, code) == 10, "code offset");
_Static_assert(offsetof(struct tvui_evdev_wire_event, value) == 12, "value offset");
#endif

/* Stable decoded event handed to the application. */
struct tvui_evdev_event {
    uint32_t seq;       /* per-device monotonic, starts at 0 */
    uint32_t device;    /* index into tvui_evdev_set.devices */
    uint32_t sec;       /* wire timestamp, seconds */
    uint32_t usec;      /* wire timestamp, microseconds */
    uint16_t type;      /* TVUI_EV_* */
    uint16_t code;      /* KEY_* for EV_KEY */
    int32_t value;      /* EV_KEY: 0 release, 1 press, 2 repeat */
    uint8_t pressed;    /* EV_KEY: tracked state after this event */
    uint8_t repeat;     /* EV_KEY value == 2 */
    uint8_t orphan;     /* release/repeat with no tracked press */
};

struct tvui_evdev_stream {
    uint32_t device;
    uint32_t seq;
    unsigned char partial[TVUI_EVDEV_WIRE_SIZE];
    size_t partial_len;
    uint8_t key_state[TVUI_EVDEV_KEY_BYTES];
    uint64_t decoded;
    uint8_t desynchronized; /* suppress keys after SYN_DROPPED until SYN_REPORT */
};

struct tvui_evdev_device {
    int fd;
    int dead;
    uint32_t index;
    char path[64];
    char name[128];
    char phys[64];
    uint8_t ev_bits[TVUI_EVDEV_EV_BYTES];
    uint8_t key_bits[TVUI_EVDEV_KEY_BYTES];
    struct tvui_evdev_stream stream;
};

struct tvui_evdev_set {
    struct tvui_evdev_device devices[TVUI_EVDEV_MAX_DEVICES];
    size_t count;
    uint64_t events;
    uint64_t disconnects;
    uint64_t read_errors;
    uint64_t dropped;       /* events ignored after the per-poll cap */
};

typedef void (*tvui_evdev_emit_fn)(void *ctx, const struct tvui_evdev_event *ev);

/* Stream decoding (no fd). Emits every decoded record, including EV_SYN/MSC.
 * A NULL emit is allowed for state-only decoding. Returns 0 or -EINVAL. */
void tvui_evdev_stream_init(struct tvui_evdev_stream *s, uint32_t device);
int tvui_evdev_stream_feed(struct tvui_evdev_stream *s, const void *data, size_t len,
                           tvui_evdev_emit_fn emit, void *ctx);

/* Set lifecycle. add_fd takes ownership of fd (closed by tvui_evdev_close). */
int tvui_evdev_set_init(struct tvui_evdev_set *set);
int tvui_evdev_add_fd(struct tvui_evdev_set *set, int fd, const char *label);
int tvui_evdev_open_path(struct tvui_evdev_set *set, const char *path);
int tvui_evdev_discover(struct tvui_evdev_set *set);
int tvui_evdev_poll(struct tvui_evdev_set *set, int timeout_ms,
                    tvui_evdev_emit_fn emit, void *ctx);
int tvui_evdev_live_count(const struct tvui_evdev_set *set);
void tvui_evdev_close(struct tvui_evdev_set *set);

/* Name for the key codes used by the current UI; NULL if unknown. */
const char *tvui_evdev_key_name(uint16_t code);

/* Remote filtering: true for the MCE IR / wt61p807 / Smart Control /
 * Remote-Input device names observed in the on-device inventory. */
int tvui_evdev_is_remote(const struct tvui_evdev_device *d);
/* Closes devices that are not remote candidates; dead entries stay in the set
 * and are skipped by poll. Returns the number of live remote devices. */
int tvui_evdev_keep_remotes(struct tvui_evdev_set *set);
/* Owner capture 20261127T152151Z: Smart Control 2016, empty phys, 95 keys.
 * Select exactly one matching device; close other descriptors only on success.
 * Never use event numbering as identity. Ambiguous/missing matches return 0. */
int tvui_evdev_matches_captured_remote(const struct tvui_evdev_device *device);
int tvui_evdev_select_captured_remote(struct tvui_evdev_set *set);


#endif /* TVUI_EVDEV_H */
