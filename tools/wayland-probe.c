/*
 * Minimal Wayland wire-protocol probe for the AU8000.
 *
 * Connects to a Wayland socket, asks for the registry, and prints every
 * advertised global (interface name + version). Uses no Wayland libraries:
 * only the kernel socket ABI and the wire format, so it links statically.
 *
 * Wire format: each message is
 *   uint32 object_id
 *   uint32 (size << 16) | opcode
 *   ... arguments (32-bit words; strings are length-prefixed and padded)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int fd;

static void put_word(unsigned char *b, size_t *o, uint32_t v)
{
    memcpy(b + *o, &v, 4);
    *o += 4;
}

static int send_msg(uint32_t obj, uint16_t opcode, const uint32_t *args, int nargs)
{
    unsigned char buf[256];
    size_t o = 0;
    uint32_t size = 8 + (uint32_t)nargs * 4;
    put_word(buf, &o, obj);
    put_word(buf, &o, (size << 16) | opcode);
    for (int i = 0; i < nargs; i++)
        put_word(buf, &o, args[i]);
    size_t sent = 0;
    while (sent < o) {
        ssize_t n = send(fd, buf + sent, o - sent, 0);
        if (n <= 0)
            return -1;
        sent += (size_t)n;
    }
    return 0;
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
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
        perror("connect");
        return 2;
    }
    printf("connected to %s\n", path);

    uint32_t registry_id = 2;
    uint32_t callback_id = 3;
    uint32_t arg;

    arg = registry_id;
    if (send_msg(1, 1, &arg, 1) != 0) { /* wl_display.get_registry */
        perror("send get_registry");
        return 3;
    }
    arg = callback_id;
    if (send_msg(1, 0, &arg, 1) != 0) { /* wl_display.sync */
        perror("send sync");
        return 3;
    }

    unsigned char buf[8192];
    size_t have = 0;
    int globals = 0;
    int done = 0;

    while (!done) {
        ssize_t n = recv(fd, buf + have, sizeof buf - have, 0);
        if (n <= 0) {
            if (n < 0)
                perror("recv");
            break;
        }
        have += (size_t)n;

        size_t off = 0;
        while (have - off >= 8) {
            uint32_t obj = rd32(buf + off);
            uint32_t word = rd32(buf + off + 4);
            uint32_t size = word >> 16;
            uint32_t opcode = word & 0xffff;
            if (size < 8 || off + size > have)
                break;

            if (obj == registry_id && opcode == 0 && size >= 20) {
                /* wl_registry.global(name, interface, version) */
                uint32_t name = rd32(buf + off + 8);
                uint32_t slen = rd32(buf + off + 12);
                uint32_t padded = (slen + 3) & ~3u;
                if (off + 16 + padded + 4 <= have) {
                    char iface[256];
                    uint32_t copy = slen < sizeof iface ? slen : sizeof iface - 1;
                    memcpy(iface, buf + off + 16, copy);
                    iface[copy] = 0;
                    uint32_t ver = rd32(buf + off + 16 + padded);
                    printf("global name=%u interface=%s version=%u\n", name, iface, ver);
                    globals++;
                }
            } else if (obj == callback_id && opcode == 0) {
                /* wl_callback.done(serial) */
                printf("sync done\n");
                done = 1;
            } else if (obj == 1 && opcode == 0) {
                printf("display error event\n");
                done = 1;
            } else {
                printf("event obj=%u opcode=%u size=%u\n", obj, opcode, size);
            }
            off += size;
        }
        if (off) {
            memmove(buf, buf + off, have - off);
            have -= off;
        }
        if (have == sizeof buf)
            break;
    }

    printf("RESULT globals=%d\n", globals);
    close(fd);
    return globals > 0 ? 0 : 4;
}
