/*
 * Excerpt of the vendor UAPI needed by the vendor-GEM probe.
 *
 * Source: 21_DTV_NikeL.zip -> tztv-hdmi-sw.tgz ->
 *   tztv-hdmi-sw/include/vd_kernel-interfaces/drm/drm_tztv.h
 * SHA-256 of that header: ce1822e2d7468fa1309cc55aab0931bc3d5594a28977be7870c8e6861685108e
 *
 * Only the definitions used here are copied; no ioctl number or layout is
 * invented. The full header also includes linux/videodev2.h and
 * linux/videodev2_tztv.h, which are not part of this excerpt.
 */
#ifndef SDP_GEM_UAPI_H
#define SDP_GEM_UAPI_H

#include <drm/drm.h>

struct sdp_drm_gem_create {
    unsigned long long size __attribute__((aligned(8)));
    unsigned int flags;
    unsigned int handle;
};

struct sdp_drm_gem_info {
    unsigned int handle __attribute__((aligned(8)));
    unsigned int flags;
    uint64_t size __attribute__((aligned(8)));
};

#define DRM_SDP_GEM_CREATE 0x00
#define DRM_SDP_GEM_GET 0x02

#define DRM_IOCTL_SDP_GEM_CREATE \
    DRM_IOWR(DRM_COMMAND_BASE + DRM_SDP_GEM_CREATE, struct sdp_drm_gem_create)
#define DRM_IOCTL_SDP_GEM_GET \
    DRM_IOWR(DRM_COMMAND_BASE + DRM_SDP_GEM_GET, struct sdp_drm_gem_info)

#define SDP_DRM_GEM_TYPE(x) ((x) & 0x7)
#define SDP_DRM_GEM_CONTIG (0x0 << 0)
#define SDP_DRM_GEM_NONCONTIG (0x1 << 0)
#define SDP_DRM_GEM_GA (0x4 << 0)

#define SDP_DRM_PLANE_MEM_TYPE(x) ((x) & 0xFC0000)
#define DRM_SDP_MEM_OSDP (1 << 18)
#define DRM_SDP_MEM_GP (1 << 19)

#endif /* SDP_GEM_UAPI_H */
