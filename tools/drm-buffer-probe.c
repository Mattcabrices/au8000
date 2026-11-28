/* Create/map/check/destroy our own 64x64 DRM dumb buffer.
 * No SETCRTC, SETPLANE, ADDFB, DRM master requests or display changes.
 * Uses the same unmodified Linux v4.1 UAPI headers as drm-query.c.
 */
#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#define __user
#include <drm/drm.h>

int main(void)
{
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open DRM"); return 1; }
    struct drm_mode_create_dumb buffer = {.width=64, .height=64, .bpp=32};
    if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &buffer)) {
        perror("CREATE_DUMB"); close(fd); return 2;
    }
    int result = 3;
    void *memory = MAP_FAILED;
    printf("PRIVATE_BUFFER handle=%u pitch=%u bytes=%llu\n", buffer.handle, buffer.pitch,
           (unsigned long long)buffer.size);
    if (buffer.pitch < 256 || buffer.pitch > 65536 || buffer.size > 16777216 ||
        buffer.size < (uint64_t)buffer.pitch * 64) {
        fputs("Unexpected buffer dimensions\n", stderr); goto cleanup;
    }
    struct drm_mode_map_dumb map = {.handle=buffer.handle};
    if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) { perror("MAP_DUMB"); goto cleanup; }
    memory = mmap(NULL, (size_t)buffer.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)map.offset);
    if (memory == MAP_FAILED) { perror("mmap private buffer"); goto cleanup; }
    for (unsigned y=0; y<64; y++) {
        uint32_t *row = (uint32_t *)((unsigned char *)memory + y*buffer.pitch);
        for (unsigned x=0; x<64; x++) row[x] = 0xff000000u | (x << 16) | (y << 8) | 0x5a;
    }
    for (unsigned y=0; y<64; y++) {
        volatile uint32_t *row = (volatile uint32_t *)((unsigned char *)memory + y*buffer.pitch);
        for (unsigned x=0; x<64; x++) if (row[x] != (0xff000000u | (x << 16) | (y << 8) | 0x5a)) {
            fputs("Buffer readback mismatch\n", stderr); goto cleanup;
        }
    }
    puts("PRIVATE_BUFFER_CPU_MAP_OK 64x64 32bpp; never attached to display");
    result = 0;
cleanup:
    if (memory != MAP_FAILED && munmap(memory, (size_t)buffer.size)) { perror("munmap"); result=4; }
    struct drm_mode_destroy_dumb destroy = {.handle=buffer.handle};
    if (ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy)) { perror("DESTROY_DUMB"); result=5; }
    else puts("PRIVATE_BUFFER_DESTROYED");
    close(fd);
    return result;
}
