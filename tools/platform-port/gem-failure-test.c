/*
 * gem-failure-test.c — offline failure-path tests for tvui-gem-buffer.h.
 *
 * No DRM device is touched. The header's open/close/ioctl/mmap/munmap calls
 * are redirected to fakes through macros after all system headers are
 * included, so the real libc prototypes stay intact.
 *
 * Covers: open failure, GEM create failure, GEM_GET failure/short size,
 * MAP_DUMB failure, mmap failure, unaligned/unrepresentable offsets,
 * non-byte bpp, zero dimensions, width and size overflow, repeated
 * allocation on a live handle, cleanup of the GEM handle on GEM_GET
 * failure, and errno preservation across cleanup.
 *
 * Build/run (WSL or Linux):
 *   cc -std=c11 -Wall -Wextra -Werror -O1 \
 *      -I tools/platform-port -I local/includes \
 *      tools/platform-port/gem-failure-test.c -o /tmp/gem-failure-test
 *   /tmp/gem-failure-test
 */
#define __user
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include "sdp_gem_uapi.h"

enum scenario {
    SCN_OK = 0,
    SCN_OPEN_FAIL,
    SCN_CREATE_FAIL,
    SCN_GET_FAIL,
    SCN_GET_SHORT,
#if SIZE_MAX < UINT64_MAX
    SCN_GET_HUGE,
#endif
    SCN_MAPDUMB_FAIL,
    SCN_MMAP_FAIL,
    SCN_OFFSET_UNALIGNED,
    SCN_OFFSET_UNREPRESENTABLE
};

static enum scenario g_scn;
static uint64_t g_create_size;
static int g_close_calls;
static unsigned char g_arena[64] __attribute__((aligned(16)));

static int fake_open(const char *path, int flags, ...)
{
    (void)path;
    (void)flags;
    if (g_scn == SCN_OPEN_FAIL) {
        errno = EACCES;
        return -1;
    }
    return 40;
}

static int fake_close(int fd)
{
    (void)fd;
    return 0;
}

static void *fake_mmap(void *addr, size_t len, int prot, int flags, int fd,
                       off_t offset)
{
    (void)addr;
    (void)len;
    (void)prot;
    (void)flags;
    (void)fd;
    (void)offset;
    if (g_scn == SCN_MMAP_FAIL) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return g_arena;
}

static int fake_munmap(void *addr, size_t len)
{
    (void)addr;
    (void)len;
    return 0;
}

static int fake_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;
    void *arg;
    (void)fd;

    va_start(ap, req);
    arg = va_arg(ap, void *);
    va_end(ap);

    switch (req) {
    case DRM_IOCTL_SDP_GEM_CREATE: {
        struct sdp_drm_gem_create *c = (struct sdp_drm_gem_create *)arg;
        if (g_scn == SCN_CREATE_FAIL) {
            errno = ENOMEM;
            return -1;
        }
        g_create_size = c->size;
        c->handle = 0x11;
        return 0;
    }
    case DRM_IOCTL_SDP_GEM_GET: {
        struct sdp_drm_gem_info *i = (struct sdp_drm_gem_info *)arg;
        if (g_scn == SCN_GET_FAIL) {
            errno = EIO;
            return -1;
        }
        i->size = g_create_size;
        if (g_scn == SCN_GET_SHORT)
            i->size = g_create_size - 1;
#if SIZE_MAX < UINT64_MAX
        if (g_scn == SCN_GET_HUGE)
            i->size = (uint64_t)SIZE_MAX + 1; /* does not fit size_t */
#endif
        return 0;
    }
    case DRM_IOCTL_MODE_MAP_DUMB: {
        struct drm_mode_map_dumb *m = (struct drm_mode_map_dumb *)arg;
        if (g_scn == SCN_MAPDUMB_FAIL) {
            errno = EINVAL;
            return -1;
        }
        if (g_scn == SCN_OFFSET_UNALIGNED)
            m->offset = 0x10000001ULL;
        else if (g_scn == SCN_OFFSET_UNREPRESENTABLE)
            m->offset = 0x8000000000000000ULL;
        else
            m->offset = 0x10000000ULL;
        return 0;
    }
    case DRM_IOCTL_GEM_CLOSE:
        g_close_calls++;
        return 0;
    default:
        errno = ENOTTY;
        return -1;
    }
}

#define open fake_open
#define close fake_close
#define ioctl fake_ioctl
#define mmap fake_mmap
#define munmap fake_munmap
#include "tvui-gem-buffer.h"
#undef open
#undef close
#undef ioctl
#undef mmap
#undef munmap

static int g_failures;

static void check(const char *name, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        g_failures++;
}

static void set_scenario(enum scenario scn)
{
    g_scn = scn;
    g_create_size = 0;
    g_close_calls = 0;
    errno = 0;
}

static int fresh_buffer(tvui_gem_buffer *b)
{
    set_scenario(SCN_OK);
    return tvui_gem_open(b, "/dev/dri/card0");
}

int main(void)
{
    tvui_gem_buffer b;
    int rc;

    /* Open failure. */
    set_scenario(SCN_OPEN_FAIL);
    rc = tvui_gem_open(&b, "/dev/dri/card0");
    check("open-failure-returns-eacces", rc == -EACCES);
    check("open-failure-closed-fd", b.fd == -1);

    /* Empty device name is rejected without calling open. */
    set_scenario(SCN_OK);
    rc = tvui_gem_open(&b, "");
    check("empty-path-einval", rc == -EINVAL);

    /* GEM create failure. */
    rc = fresh_buffer(&b);
    check("fake-open-succeeds", rc == 0 && b.fd == 40);
    g_scn = SCN_CREATE_FAIL;
    rc = tvui_gem_alloc(&b, 640, 480, 32);
    check("create-enomem", rc == -ENOMEM);
    check("create-failure-no-handle", b.handle == 0);
    tvui_gem_close(&b);

    /* GEM_GET ioctl failure: handle must be closed, error preserved. */
    rc = fresh_buffer(&b);
    check("alloc-setup-open", rc == 0);
    g_scn = SCN_GET_FAIL;
    errno = 0;
    rc = tvui_gem_alloc(&b, 640, 480, 32);
    check("get-ioctl-eio", rc == -EIO);
    check("get-ioctl-closed-handle", g_close_calls == 1 && b.handle == 0);
    check("get-ioctl-errno-preserved", errno == EIO);
    tvui_gem_close(&b);

    /* GEM_GET reports fewer bytes than the renderer needs. */
    rc = fresh_buffer(&b);
    check("short-setup-open", rc == 0);
    g_scn = SCN_GET_SHORT;
    rc = tvui_gem_alloc(&b, 640, 480, 32);
    check("get-short-einval", rc == -EINVAL);
    check("get-short-closed-handle", g_close_calls == 1 && b.handle == 0);
    tvui_gem_close(&b);

#if SIZE_MAX < UINT64_MAX
    /* GEM_GET size that cannot be represented in size_t (32-bit build). */
    rc = fresh_buffer(&b);
    check("huge-setup-open", rc == 0);
    g_scn = SCN_GET_HUGE;
    rc = tvui_gem_alloc(&b, 64, 64, 32);
    check("get-huge-eoverflow", rc == -EOVERFLOW);
    check("get-huge-closed-handle", g_close_calls == 1 && b.handle == 0);
    tvui_gem_close(&b);
#endif

    /* Argument validation. */
    rc = fresh_buffer(&b);
    check("validation-setup-open", rc == 0);
    check("zero-width-einval", tvui_gem_alloc(&b, 0, 10, 32) == -EINVAL);
    check("zero-height-einval", tvui_gem_alloc(&b, 10, 0, 32) == -EINVAL);
    check("zero-bpp-einval", tvui_gem_alloc(&b, 10, 10, 0) == -EINVAL);
    check("twelve-bpp-einval", tvui_gem_alloc(&b, 10, 10, 12) == -EINVAL);
    check("width-overflow", tvui_gem_alloc(&b, UINT32_MAX, 10, 32) == -EOVERFLOW);
#if SIZE_MAX <= UINT32_MAX
    check("size-overflow-32bit", tvui_gem_alloc(&b, 0x3FFFFFFFu, 2, 32) == -EOVERFLOW);
#endif
    check("validation-no-handle", b.handle == 0);
    tvui_gem_close(&b);

    /* Alloc/map success and repeated allocation on a live handle. */
    rc = fresh_buffer(&b);
    check("success-setup-open", rc == 0);
    rc = tvui_gem_alloc(&b, 320, 200, 32);
    check("alloc-success", rc == 0 && b.handle == 0x11);
    check("alloc-stride", b.stride == 320 * 4);
    check("alloc-size-covers-bytes", b.size == (size_t)320 * 200 * 4);
    rc = tvui_gem_alloc(&b, 64, 64, 32);
    check("repeated-alloc-ebusy", rc == -EBUSY);

    g_scn = SCN_MAPDUMB_FAIL;
    rc = tvui_gem_map(&b);
    check("mapdumb-einval", rc == -EINVAL);

    g_scn = SCN_MMAP_FAIL;
    rc = tvui_gem_map(&b);
    check("mmap-enomem", rc == -ENOMEM);

    g_scn = SCN_OFFSET_UNALIGNED;
    rc = tvui_gem_map(&b);
    check("offset-unaligned-einval", rc == -EINVAL);

    g_scn = SCN_OFFSET_UNREPRESENTABLE;
    rc = tvui_gem_map(&b);
    check("offset-unrepresentable-eoverflow", rc == -EOVERFLOW);

    g_scn = SCN_OK;
    rc = tvui_gem_map(&b);
    check("map-success", rc == 0 && b.pixels == g_arena && b.mapped == 1);
    rc = tvui_gem_map(&b);
    check("repeated-map-ebusy", rc == -EBUSY);

    /* Cleanup preserves errno. */
    errno = 1234;
    tvui_gem_unmap(&b);
    check("unmap-preserves-errno", errno == 1234);
    check("unmap-clears-state", b.pixels == NULL && b.mapped == 0);

    errno = 1234;
    tvui_gem_free(&b);
    check("free-preserves-errno", errno == 1234);
    check("free-closes-handle", b.handle == 0);

    errno = 1234;
    tvui_gem_close(&b);
    check("close-preserves-errno", errno == 1234);
    check("close-clears-fd", b.fd == -1);

    printf("RESULT %s failures=%d\n",
           g_failures == 0 ? "GEM_FAILURE_TESTS_OK" : "GEM_FAILURE_TESTS_FAILED",
           g_failures);
    return g_failures == 0 ? 0 : 1;
}
