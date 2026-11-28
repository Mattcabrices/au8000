/*
 * tvui-gem-buffer.h — reusable vendor-GEM render buffer for the AU8000.
 *
 * Wraps SDP_GEM_CREATE (CONTIG|OSDP), GEM_GET, MAP_DUMB, mmap and cleanup.
 * The buffer is CPU-mappable; no CRTC/plane/framebuffer is touched here.
 *
 * The vendor UAPI is the exact excerpt in sdp_gem_uapi.h (provenance there).
 * Build with: -I tools/platform-port -I local/includes
 *
 * Error policy: functions return 0 or a negative errno and preserve errno
 * across cleanup ioctls. The caller owns the buffer struct and must call
 * tvui_gem_close() even after a partial failure.
 */
#ifndef TVUI_GEM_BUFFER_H
#define TVUI_GEM_BUFFER_H

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#define __user
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include "sdp_gem_uapi.h"

typedef struct {
    int fd;
    uint32_t handle;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t bpp;
    size_t size;
    void *pixels;
    int mapped;
} tvui_gem_buffer;

static inline void tvui_gem_init(tvui_gem_buffer *b)
{
    memset(b, 0, sizeof *b);
    b->fd = -1;
}

/* Opens the DRM node. Returns 0 or a negative errno. */
static inline int tvui_gem_open(tvui_gem_buffer *b, const char *card)
{
    tvui_gem_init(b);
    if (!card || !*card) return -EINVAL;
    b->fd = open(card, O_RDWR
#ifdef O_CLOEXEC
                 | O_CLOEXEC
#endif
                 );
    if (b->fd < 0)
        return -errno;
    return 0;
}

/* Allocates a CONTIG|OSDP vendor GEM buffer. Returns 0 or a negative errno. */
static inline int tvui_gem_alloc(tvui_gem_buffer *b, uint32_t width, uint32_t height,
                                 uint32_t bpp)
{
    if (b->fd < 0) return -EBADF;
    if (b->handle != 0 || b->mapped || b->pixels != NULL) return -EBUSY;
    if (width == 0 || height == 0 || bpp == 0) return -EINVAL;
    if ((bpp & 7u) != 0 || bpp > 128) return -EINVAL;

    uint32_t bytes_per_pixel = bpp / 8u;
    if (bytes_per_pixel == 0) return -EINVAL;
    if (width > UINT32_MAX / bytes_per_pixel) return -EOVERFLOW;
    uint32_t stride = width * bytes_per_pixel;
    uint64_t size64 = (uint64_t)stride * (uint64_t)height;
    if (size64 == 0 || size64 > (uint64_t)SIZE_MAX) return -EOVERFLOW;

    struct sdp_drm_gem_create create;
    memset(&create, 0, sizeof create);
    create.size = size64;
    create.flags = 0; /* SDP_DRM_GEM_CONTIG | DRM_SDP_MEM_OSDP */
    errno = 0;
    if (ioctl(b->fd, DRM_IOCTL_SDP_GEM_CREATE, &create) < 0)
        return -errno;
    if (create.handle == 0) return -EIO;

    struct sdp_drm_gem_info info;
    memset(&info, 0, sizeof info);
    info.handle = create.handle;
    errno = 0;
    int get_rc = ioctl(b->fd, DRM_IOCTL_SDP_GEM_GET, &info);
    int get_errno = errno;
    if (get_rc < 0 || info.size < size64 || info.size > (uint64_t)SIZE_MAX) {
        int failure;
        if (get_rc < 0)
            failure = -(get_errno ? get_errno : EIO);
        else if (info.size < size64)
            failure = -EINVAL;      /* GEM_GET must cover the renderer bytes */
        else
            failure = -EOVERFLOW;   /* real size does not fit size_t */
        struct drm_gem_close close_args;
        memset(&close_args, 0, sizeof close_args);
        close_args.handle = create.handle;
        ioctl(b->fd, DRM_IOCTL_GEM_CLOSE, &close_args);
        errno = get_errno;
        return failure;
    }

    b->handle = create.handle;
    b->width = width;
    b->height = height;
    b->bpp = bpp;
    b->stride = stride;
    b->size = (size_t)info.size;
    return 0;
}

/* Maps the buffer for CPU access. Returns 0 or a negative errno. */
static inline int tvui_gem_map(tvui_gem_buffer *b)
{
    if (b->fd < 0) return -EBADF;
    if (b->handle == 0) return -EINVAL;
    if (b->mapped || b->pixels != NULL) return -EBUSY;
    if (b->size == 0) return -EINVAL;

    struct drm_mode_map_dumb map;
    memset(&map, 0, sizeof map);
    map.handle = b->handle;
    errno = 0;
    if (ioctl(b->fd, DRM_IOCTL_MODE_MAP_DUMB, &map) < 0)
        return -errno;
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) page_size = 4096;
    if (map.offset % (uint64_t)page_size != 0)
        return -EINVAL;
    off_t offset = (off_t)map.offset;
    if (offset < 0 || (uint64_t)offset != map.offset)
        return -EOVERFLOW;

    void *p = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED,
                   b->fd, offset);
    if (p == MAP_FAILED)
        return -errno;
    b->pixels = p;
    b->mapped = 1;
    return 0;
}

static inline void tvui_gem_unmap(tvui_gem_buffer *b)
{
    int saved = errno;
    if (b->mapped && b->pixels) {
        munmap(b->pixels, b->size);
        b->pixels = NULL;
        b->mapped = 0;
    }
    errno = saved;
}

/* Closes the GEM handle. Keeps the DRM fd open for other buffers. */
static inline void tvui_gem_free(tvui_gem_buffer *b)
{
    int saved = errno;
    tvui_gem_unmap(b);
    if (b->fd >= 0 && b->handle) {
        struct drm_gem_close close_args;
        memset(&close_args, 0, sizeof close_args);
        close_args.handle = b->handle;
        ioctl(b->fd, DRM_IOCTL_GEM_CLOSE, &close_args);
        b->handle = 0;
    }
    errno = saved;
}

static inline void tvui_gem_close(tvui_gem_buffer *b)
{
    int saved = errno;
    tvui_gem_free(b);
    if (b->fd >= 0) {
        close(b->fd);
        b->fd = -1;
    }
    errno = saved;
}

#endif /* TVUI_GEM_BUFFER_H */
