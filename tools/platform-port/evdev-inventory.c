/*
 * Passive evdev inventory for the AU8000.
 *
 * Opens every /dev/input/eventN read-only (never EVIOCGRAB) and prints the
 * device name, phys and capability counts. With --capture seconds it polls
 * for input_event records and prints them. It does not consume events from
 * other readers: evdev delivers to every open client.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <linux/input.h>

#define MAX_DEV 64
#define BITS_PER_LONG (8 * sizeof(unsigned long))
#define NBITS(max) ((max + BITS_PER_LONG) / BITS_PER_LONG)

static int fds[MAX_DEV];
static char names[MAX_DEV][128];
static int count;

static int bit_count(const unsigned long *bits, int n)
{
    int total = 0;
    for (int i = 0; i < n; i++)
        for (unsigned long v = bits[i]; v; v &= v - 1)
            total++;
    return total;
}

int main(int argc, char **argv)
{
    int capture = 0;
    if (argc > 2 && !strcmp(argv[1], "--capture"))
        capture = atoi(argv[2]);

    for (int i = 0; i < MAX_DEV; i++) {
        char path[64];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        char name[128] = {0}, phys[128] = {0};
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) < 0) name[0] = 0;
        if (ioctl(fd, EVIOCGPHYS(sizeof phys - 1), phys) < 0) phys[0] = 0;
        unsigned long evbits[NBITS(EV_MAX)] = {0};
        unsigned long keybits[NBITS(KEY_MAX)] = {0};
        unsigned long absbits[NBITS(ABS_MAX)] = {0};
        unsigned long relbits[NBITS(REL_MAX)] = {0};
        unsigned long mscbits[NBITS(MSC_MAX)] = {0};
        ioctl(fd, EVIOCGBIT(0, sizeof evbits), evbits);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keybits), keybits);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof absbits), absbits);
        ioctl(fd, EVIOCGBIT(EV_REL, sizeof relbits), relbits);
        ioctl(fd, EVIOCGBIT(EV_MSC, sizeof mscbits), mscbits);
        printf("DEV %s name=\"%s\" phys=\"%s\" ev=%d keys=%d abs=%d rel=%d msc=%d\n",
               path, name, phys,
               bit_count(evbits, NBITS(EV_MAX)),
               bit_count(keybits, NBITS(KEY_MAX)),
               bit_count(absbits, NBITS(ABS_MAX)),
               bit_count(relbits, NBITS(REL_MAX)),
               bit_count(mscbits, NBITS(MSC_MAX)));
        fds[count] = fd;
        snprintf(names[count], sizeof names[count], "%s", name);
        count++;
    }
    printf("INVENTORY count=%d\n", count);

    if (capture > 0 && count > 0) {
        struct pollfd p[MAX_DEV];
        for (int i = 0; i < count; i++) {
            p[i].fd = fds[i];
            p[i].events = POLLIN;
            p[i].revents = 0;
        }
        time_t end = time(NULL) + capture;
        printf("CAPTURE_START seconds=%d\n", capture);
        while (time(NULL) < end) {
            int r = poll(p, (nfds_t)count, 500);
            if (r <= 0)
                continue;
            for (int i = 0; i < count; i++) {
                if (!(p[i].revents & POLLIN))
                    continue;
                struct input_event ev;
                while (read(fds[i], &ev, sizeof ev) == (ssize_t)sizeof ev)
                    printf("EVENT %s type=%u code=%u value=%d\n",
                           names[i], ev.type, ev.code, ev.value);
            }
        }
        printf("CAPTURE_DONE seconds=%d\n", capture);
    }

    for (int i = 0; i < count; i++)
        close(fds[i]);
    return 0;
}
