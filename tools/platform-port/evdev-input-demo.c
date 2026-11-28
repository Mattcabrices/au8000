/*
 * evdev-input-demo.c — passive remote-input observer for the AU8000.
 *
 * Discovers /dev/input/event*, prints device metadata, then decodes key
 * events for a bounded number of seconds. Never grabs, injects or writes.
 * Run it while pressing remote keys to confirm the direct-input path:
 *
 *   evdev-input-demo --seconds 15
 *   evdev-input-demo --seconds 15 --path /dev/input/event4
 *
 * Actual remote presses are unverified until this prints KEY lines.
 */
#define _POSIX_C_SOURCE 200809L
#include "tvui-evdev.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <time.h>

struct opts {
    int all;
    unsigned long long printed;
};

static int popcount_bytes(const uint8_t *p, size_t n)
{
    int total = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t v = p[i];
        while (v) {
            total += v & 1u;
            v >>= 1;
        }
    }
    return total;
}

static void on_event(void *ctx, const struct tvui_evdev_event *ev)
{
    struct opts *o = (struct opts *)ctx;
    if (!o->all && ev->type != TVUI_EV_KEY)
        return;
    const char *name = ev->type == TVUI_EV_KEY ? tvui_evdev_key_name(ev->code) : NULL;
    printf("EV dev=%" PRIu32 " seq=%" PRIu32 " t=%" PRIu32 ".%06" PRIu32
           " type=%u code=%u name=%s value=%d pressed=%u repeat=%u orphan=%u\n",
           ev->device, ev->seq, ev->sec, ev->usec, ev->type, ev->code,
           name ? name : "-", ev->value, ev->pressed, ev->repeat, ev->orphan);
    fflush(stdout);
    o->printed++;
}

static double elapsed_seconds(const struct timespec *start)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)(now.tv_sec - start->tv_sec) +
           (double)(now.tv_nsec - start->tv_nsec) / 1e9;
}

int main(int argc, char **argv)
{
    int seconds = 10;
    int all = 0;
    int remotes_only = 0;
    const char *paths[8];
    int npaths = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--path") && i + 1 < argc && npaths < 8)
            paths[npaths++] = argv[++i];
        else if (!strcmp(argv[i], "--all"))
            all = 1;
        else if (!strcmp(argv[i], "--remotes-only"))
            remotes_only = 1;
        else {
            fprintf(stderr, "usage: %s [--seconds 1..60] [--path DEV]... "
                            "[--remotes-only] [--all]\n", argv[0]);
            return 2;
        }
    }
    if (seconds < 1 || seconds > 60) {
        fprintf(stderr, "--seconds must be 1..60\n");
        return 2;
    }

    struct tvui_evdev_set set;
    tvui_evdev_set_init(&set);
    int opened = 0;
    if (npaths) {
        for (int i = 0; i < npaths; i++) {
            int rc = tvui_evdev_open_path(&set, paths[i]);
            if (rc == 0)
                opened++;
            else
                fprintf(stderr, "open %s: %s (%d)\n", paths[i], strerror(-rc), rc);
        }
    } else {
        opened = tvui_evdev_discover(&set);
    }
    if (remotes_only) {
        int kept = tvui_evdev_keep_remotes(&set);
        printf("REMOTES_ONLY kept=%d of opened=%d\n", kept, opened);
        opened = kept;
    }

    printf("WIRE size=%zu type_off=%zu code_off=%zu value_off=%zu\n",
           sizeof(struct tvui_evdev_wire_event),
           offsetof(struct tvui_evdev_wire_event, type),
           offsetof(struct tvui_evdev_wire_event, code),
           offsetof(struct tvui_evdev_wire_event, value));
    for (size_t i = 0; i < set.count; i++) {
        struct tvui_evdev_device *d = &set.devices[i];
        printf("DEV idx=%zu path=%s name=\"%s\" phys=\"%s\" key_bits=%d ev_bits=%d\n",
               i, d->path, d->name, d->phys,
               popcount_bytes(d->key_bits, sizeof d->key_bits),
               popcount_bytes(d->ev_bits, sizeof d->ev_bits));
    }
    printf("DEVICES opened=%d requested_seconds=%d\n", opened, seconds);
    fflush(stdout);

    struct opts o = { .all = all, .printed = 0 };
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int rc = 0;
    while (elapsed_seconds(&start) < (double)seconds) {
        rc = tvui_evdev_poll(&set, 200, on_event, &o);
        if (rc < 0) {
            fprintf(stderr, "poll: %s (%d)\n", strerror(-rc), rc);
            break;
        }
    }
    printf("SUMMARY opened=%d events=%" PRIu64 " printed=%llu disconnects=%" PRIu64
           " read_errors=%" PRIu64 " dropped=%" PRIu64 " rc=%d\n",
           opened, set.events, o.printed, set.disconnects, set.read_errors,
           set.dropped, rc);
    tvui_evdev_close(&set);
    return rc < 0 ? 1 : 0;
}
