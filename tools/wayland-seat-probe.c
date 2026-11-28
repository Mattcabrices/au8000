/*
 * Second-stage Wayland probe: beyond listing globals, actually bind wl_seat
 * and report its name and capability flags. No surface is created and
 * nothing is drawn, so the TV's display is not disturbed.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int fd;
static uint32_t next_id = 2;
static uint32_t registry_id, callback_id, seat_id;
static int seat_bound;
static int phase;
static int seat_name_done, seat_caps_done;

static void put32(unsigned char *b, size_t *o, uint32_t v)
{
    memcpy(b + *o, &v, 4);
    *o += 4;
}

static void put_str(unsigned char *b, size_t *o, const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    put32(b, o, n);
    memcpy(b + *o, s, n);
    *o += n;
    while (*o & 3u)
        b[(*o)++] = 0;
}

static int send_raw(const unsigned char *b, size_t n)
{
    size_t sent = 0;
    while (sent < n) {
        ssize_t r = send(fd, b + sent, n - sent, 0);
        if (r <= 0)
            return -1;
        sent += (size_t)r;
    }
    return 0;
}

static int send_msg(uint32_t obj, uint16_t opcode, const uint32_t *args, int nargs)
{
    unsigned char b[512];
    size_t o = 0;
    uint32_t size = 8 + (uint32_t)nargs * 4;
    put32(b, &o, obj);
    put32(b, &o, (size << 16) | opcode);
    for (int i = 0; i < nargs; i++)
        put32(b, &o, args[i]);
    return send_raw(b, o);
}

static int send_sync(void)
{
    callback_id = next_id++;
    return send_msg(1, 0, &callback_id, 1);
}

static int send_bind(uint32_t name, const char *iface, uint32_t version, uint32_t new_id)
{
    unsigned char b[512];
    size_t o = 0;
    put32(b, &o, registry_id);
    put32(b, &o, 0); /* placeholder for size/opcode */
    put32(b, &o, name);
    put_str(b, &o, iface);
    put32(b, &o, version);
    put32(b, &o, new_id);
    uint32_t size = (uint32_t)o;
    uint32_t word = (size << 16) | 0;
    memcpy(b + 4, &word, 4);
    return send_raw(b, o);
}

static uint32_t rd32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/run/wayland-0";
    struct sockaddr_un sa;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) { perror("connect"); return 2; }

    registry_id = next_id++;
    uint32_t arg = registry_id;
    if (send_msg(1, 1, &arg, 1) || send_sync()) { perror("send"); return 3; }
    phase = 1;

    unsigned char buf[8192];
    size_t have = 0;
    int seat_global_name = -1;
    int done = 0;

    while (!done) {
        ssize_t n = recv(fd, buf + have, sizeof buf - have, 0);
        if (n <= 0) break;
        have += (size_t)n;

        size_t off = 0;
        while (have - off >= 8) {
            uint32_t obj = rd32(buf + off);
            uint32_t word = rd32(buf + off + 4);
            uint32_t size = word >> 16, opcode = word & 0xffff;
            if (size < 8 || off + size > have) break;

            if (obj == registry_id && opcode == 0 && size >= 20) {
                uint32_t name = rd32(buf + off + 8);
                uint32_t slen = rd32(buf + off + 12);
                uint32_t padded = (slen + 3) & ~3u;
                if (off + 16 + padded + 4 <= have) {
                    char iface[256];
                    uint32_t copy = slen < sizeof iface ? slen : sizeof iface - 1;
                    memcpy(iface, buf + off + 16, copy);
                    iface[copy] = 0;
                    if (!strcmp(iface, "wl_seat"))
                        seat_global_name = (int)name;
                }
            } else if (obj == callback_id && opcode == 0) {
                if (phase == 1) {
                    if (seat_global_name < 0) {
                        printf("FAIL no wl_seat global\n");
                        return 5;
                    }
                    seat_id = next_id++;
                    printf("binding wl_seat name=%d version=4 as id=%u\n",
                           seat_global_name, seat_id);
                    if (send_bind((uint32_t)seat_global_name, "wl_seat", 4, seat_id) || send_sync()) {
                        perror("send bind");
                        return 6;
                    }
                    seat_bound = 1;
                    phase = 2;
                } else {
                    done = 1;
                }
            } else if (seat_bound && obj == seat_id && opcode == 0) {
                uint32_t caps = rd32(buf + off + 8);
                printf("seat capabilities=0x%x pointer=%d keyboard=%d touch=%d\n",
                       caps, !!(caps & 1), !!(caps & 2), !!(caps & 4));
                seat_caps_done = 1;
            } else if (seat_bound && obj == seat_id && opcode == 1) {
                uint32_t slen = rd32(buf + off + 8);
                char name[128];
                uint32_t copy = slen < sizeof name ? slen : sizeof name - 1;
                memcpy(name, buf + off + 12, copy);
                name[copy] = 0;
                printf("seat name=%s\n", name);
                seat_name_done = 1;
            } else if (obj == 1 && opcode == 0) {
                printf("display error event\n");
                done = 1;
            } else if (obj == registry_id && opcode == 1) {
                /* global_remove */
            } else if (obj == callback_id && opcode == 1) {
                /* delete_id */
            }
            off += size;
        }
        if (off) { memmove(buf, buf + off, have - off); have -= off; }
        if (have == sizeof buf) break;
    }

    printf("RESULT seat_bound=%d caps=%d name=%d\n",
           seat_bound, seat_caps_done, seat_name_done);
    close(fd);
    return (seat_bound && (seat_caps_done || seat_name_done)) ? 0 : 7;
}
