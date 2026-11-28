/*
 * Vendor-GEM private-buffer probe for the AU8000.
 *
 * Control: generic dumb buffer (CREATE/DUMB/MAP/mmap/destroy).
 * Test: vendor SDP_GEM_CREATE (CONTIG|OSDP, then CONTIG|GP), GEM_GET,
 * MAP_DUMB, CPU mmap, fill/readback, munmap, GEM_CLOSE.
 *
 * The vendor UAPI is the exact excerpt in sdp_gem_uapi.h (provenance there).
 * Nothing is attached to a CRTC, plane or framebuffer.
 */
#define _GNU_SOURCE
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

static int fd;

static int xioctl(unsigned long request, void *arg, const char *name)
{
    errno = 0;
    int result = ioctl(fd, request, arg);
    printf("%s req=0x%lx ret=%d errno=%d (%s)\n",
           name, request, result, errno, strerror(errno));
    return result;
}

static int dumb_control(void)
{
    struct drm_mode_create_dumb create;
    memset(&create, 0, sizeof create);
    create.width = 64;
    create.height = 64;
    create.bpp = 32;
    if (xioctl(DRM_IOCTL_MODE_CREATE_DUMB, &create, "DUMB_CREATE") != 0) {
        printf("DUMB_RESULT create=FAIL\n");
        return -1;
    }
    printf("DUMB_CREATE handle=%u pitch=%u size=%llu\n",
           create.handle, create.pitch, (unsigned long long)create.size);

    int mapped = -1;
    struct drm_mode_map_dumb map;
    memset(&map, 0, sizeof map);
    map.handle = create.handle;
    if (xioctl(DRM_IOCTL_MODE_MAP_DUMB, &map, "DUMB_MAP") == 0) {
        printf("DUMB_MAP offset=0x%llx\n", (unsigned long long)map.offset);
        void *p = mmap(NULL, (size_t)create.size, PROT_READ | PROT_WRITE,
                       MAP_SHARED, fd, (off_t)map.offset);
        printf("DUMB_MMAP ret=%p errno=%d (%s)\n", p, errno, strerror(errno));
        if (p != MAP_FAILED) {
            mapped = 0;
            munmap(p, (size_t)create.size);
        }
    }
    struct drm_mode_destroy_dumb destroy;
    memset(&destroy, 0, sizeof destroy);
    destroy.handle = create.handle;
    xioctl(DRM_IOCTL_MODE_DESTROY_DUMB, &destroy, "DUMB_DESTROY");
    printf("DUMB_RESULT mmap=%s\n", mapped == 0 ? "OK" : "FAIL");
    return mapped;
}

static int vendor_try(unsigned int flags, const char *label)
{
    struct sdp_drm_gem_create create;
    memset(&create, 0, sizeof create);
    create.size = 64ull * 64ull * 4ull;
    create.flags = flags;
    if (xioctl(DRM_IOCTL_SDP_GEM_CREATE, &create, "VENDOR_CREATE") != 0) {
        printf("VENDOR_CREATE_FAILED %s errno=%d\n", label, errno);
        return -1;
    }
    printf("VENDOR_CREATE_OK %s handle=%u flags=0x%x\n", label, create.handle, create.flags);

    struct sdp_drm_gem_info info;
    memset(&info, 0, sizeof info);
    info.handle = create.handle;
    if (xioctl(DRM_IOCTL_SDP_GEM_GET, &info, "VENDOR_GET") == 0)
        printf("VENDOR_GET_OK handle=%u flags=0x%x size=%llu\n",
               info.handle, info.flags, (unsigned long long)info.size);
    else
        printf("VENDOR_GET_FAILED errno=%d\n", errno);

    size_t size = info.size ? (size_t)info.size : (size_t)create.size;
    int result = -2;
    struct drm_mode_map_dumb map;
    memset(&map, 0, sizeof map);
    map.handle = create.handle;
    if (xioctl(DRM_IOCTL_MODE_MAP_DUMB, &map, "VENDOR_MAP") != 0) {
        printf("VENDOR_MAP_FAILED errno=%d\n", errno);
    } else {
        printf("VENDOR_MAP offset=0x%llx size=%zu\n",
               (unsigned long long)map.offset, size);
        void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED,
                       fd, (off_t)map.offset);
        printf("VENDOR_MMAP ret=%p errno=%d (%s)\n", p, errno, strerror(errno));
        if (p != MAP_FAILED) {
            unsigned char *bytes = (unsigned char *)p;
            for (size_t i = 0; i < size; i++)
                bytes[i] = (unsigned char)(i * 7u + 3u);
            int bad = 0;
            for (size_t i = 0; i < size; i++)
                if (bytes[i] != (unsigned char)(i * 7u + 3u))
                    bad++;
            printf("VENDOR_READBACK %s size=%zu bad=%d\n",
                   bad ? "FAIL" : "OK", size, bad);
            result = bad ? -3 : 0;
            munmap(p, size);
        }
    }
    struct drm_gem_close close_args;
    memset(&close_args, 0, sizeof close_args);
    close_args.handle = create.handle;
    xioctl(DRM_IOCTL_GEM_CLOSE, &close_args, "VENDOR_CLOSE");
    return result;
}

int main(int argc, char **argv)
{
    int run_dumb = (argc > 1 && !strcmp(argv[1], "--all"));
    printf("SDP_GEM_PROBE sizeof_create=%zu sizeof_info=%zu "
           "create_ioctl=0x%lx get_ioctl=0x%lx\n",
           sizeof(struct sdp_drm_gem_create), sizeof(struct sdp_drm_gem_info),
           (unsigned long)DRM_IOCTL_SDP_GEM_CREATE,
           (unsigned long)DRM_IOCTL_SDP_GEM_GET);

    fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        printf("OPEN_FAILED errno=%d (%s)\n", errno, strerror(errno));
        return 2;
    }
    char name[128] = {0}, desc[256] = {0};
    struct drm_version version;
    memset(&version, 0, sizeof version);
    version.name = name;
    version.name_len = sizeof name - 1;
    version.desc = desc;
    version.desc_len = sizeof desc - 1;
    if (xioctl(DRM_IOCTL_VERSION, &version, "DRIVER_VERSION") == 0)
        printf("DRIVER %s %d.%d.%d desc=%s\n", name, version.version_major,
               version.version_minor, version.version_patchlevel, desc);

    int dumb_result = -1;
    if (run_dumb)
        dumb_result = dumb_control();

    int vendor_result = vendor_try(0, "CONTIG|OSDP(0)");
    if (vendor_result != 0)
        vendor_result = vendor_try(DRM_SDP_MEM_GP, "CONTIG|GP");

    printf("RESULT dumb_mmap=%s vendor_mmap=%s\n",
           run_dumb ? (dumb_result == 0 ? "OK" : "FAIL") : "skipped",
           vendor_result == 0 ? "OK" : (vendor_result == -1 ? "CREATE_FAIL" : "MAP_FAIL"));
    close(fd);
    return vendor_result == 0 ? 0 : 1;
}
