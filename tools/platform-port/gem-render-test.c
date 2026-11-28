/*
 * Headless vendor-GEM render-buffer test.
 *
 * Allocates a CONTIG|OSDP buffer (default 1920x1080x32), maps it, fills an
 * opaque ARGB pattern, verifies the readback, and cleans up. No display
 * attachment, no modeset, no compositor interaction.
 *
 * Usage: gem-render-test [width height]
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "tvui-gem-buffer.h"

static double ms_between(const struct timespec *a, const struct timespec *b)
{
    return (double)(b->tv_sec - a->tv_sec) * 1000.0 +
           (double)(b->tv_nsec - a->tv_nsec) / 1e6;
}

int main(int argc, char **argv)
{
    uint32_t width = 1920, height = 1080;
    if (argc > 2) {
        width = (uint32_t)strtoul(argv[1], NULL, 0);
        height = (uint32_t)strtoul(argv[2], NULL, 0);
    }

    tvui_gem_buffer buffer;
    int result = tvui_gem_open(&buffer, "/dev/dri/card0");
    printf("OPEN rc=%d errno=%d (%s)\n", result, errno, strerror(errno));
    if (result)
        return 1;

    struct timespec t0, t1, t2, t3;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    result = tvui_gem_alloc(&buffer, width, height, 32);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    printf("ALLOC rc=%d errno=%d width=%u height=%u stride=%u size=%zu\n",
           result, errno, buffer.width, buffer.height, buffer.stride, buffer.size);
    if (result) {
        tvui_gem_close(&buffer);
        return 2;
    }

    result = tvui_gem_map(&buffer);
    clock_gettime(CLOCK_MONOTONIC, &t2);
    printf("MAP rc=%d errno=%d pixels=%p\n", result, errno, buffer.pixels);
    if (result) {
        tvui_gem_close(&buffer);
        return 3;
    }

    size_t count = (size_t)buffer.width * buffer.height;
    uint32_t *pixels = (uint32_t *)buffer.pixels;
    for (size_t i = 0; i < count; i++)
        pixels[i] = 0xFF000000u | (uint32_t)((i * 7u) & 0xFFFFFFu);
    int bad = 0;
    for (size_t i = 0; i < count; i++)
        if (pixels[i] != (0xFF000000u | (uint32_t)((i * 7u) & 0xFFFFFFu)))
            bad++;
    clock_gettime(CLOCK_MONOTONIC, &t3);
    printf("PATTERN bad=%d\n", bad);
    printf("SAMPLE first=%08x mid=%08x last=%08x\n",
           pixels[0], pixels[count / 2], pixels[count - 1]);
    printf("TIMES alloc_ms=%.3f map_ms=%.3f fill_and_check_ms=%.3f\n",
           ms_between(&t0, &t1), ms_between(&t1, &t2), ms_between(&t2, &t3));

    /* Create/destroy a DRM framebuffer object around the mapped GEM buffer.
     * No plane, CRTC or scanout attachment is performed. */
    struct drm_mode_fb_cmd2 fb;
    memset(&fb, 0, sizeof fb);
    fb.width = buffer.width;
    fb.height = buffer.height;
    fb.pixel_format = 0x34325258u; /* DRM_FORMAT_XRGB8888 */
    fb.handles[0] = buffer.handle;
    fb.pitches[0] = buffer.stride;
    errno = 0;
    int addfb = ioctl(buffer.fd, DRM_IOCTL_MODE_ADDFB2, &fb);
    printf("ADDFB2 ret=%d errno=%d (%s) fb=%u\n",
           addfb, errno, strerror(errno), fb.fb_id);
    if (addfb == 0) {
        errno = 0;
        int rmfb = ioctl(buffer.fd, DRM_IOCTL_MODE_RMFB, &fb.fb_id);
        printf("RMFB ret=%d errno=%d (%s)\n", rmfb, errno, strerror(errno));
    }

    tvui_gem_unmap(&buffer);
    tvui_gem_free(&buffer);
    tvui_gem_close(&buffer);
    printf("RESULT %s\n", bad == 0 ? "GEM_RENDER_OK" : "GEM_RENDER_PATTERN_FAIL");
    return bad == 0 ? 0 : 4;
}