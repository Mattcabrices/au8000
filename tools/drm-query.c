/* Read-only DRM/KMS inventory, using unmodified Linux v4.1 UAPI headers.
 * Never requests DRM master, sets a mode, allocates a buffer, or maps memory.
 * Build: zig cc -target arm-linux-musleabihf -static -O2 -I local/includes tools/drm-query.c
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
#define __user
#include <drm/drm.h>

#define LIMIT 64u
#define PTR(p) ((__u64)(uintptr_t)(p))
_Static_assert(sizeof(struct drm_mode_modeinfo) == 68, "mode UAPI layout");
_Static_assert(sizeof(struct drm_mode_card_res) == 64, "resources UAPI layout");
_Static_assert(sizeof(struct drm_mode_get_connector) == 80, "connector UAPI layout");

/* An explicit request allowlist keeps this diagnostic query-only. */
static int query(int fd, unsigned long request, void *argument)
{
    switch (request) {
        case DRM_IOCTL_VERSION: case DRM_IOCTL_GET_CAP:
        case DRM_IOCTL_MODE_GETRESOURCES: case DRM_IOCTL_MODE_GETCONNECTOR:
        case DRM_IOCTL_MODE_GETCRTC: case DRM_IOCTL_MODE_GETENCODER:
        case DRM_IOCTL_MODE_GETPLANERESOURCES: case DRM_IOCTL_MODE_GETPLANE:
            break;
        default: errno = EINVAL; return -1;
    }
    int result;
    do { result = ioctl(fd, request, argument); } while (result < 0 && errno == EINTR);
    return result;
}

static void cap(int fd, const char *name, uint64_t id)
{
    struct drm_get_cap c = {.capability = id};
    if (query(fd, DRM_IOCTL_GET_CAP, &c)) printf("cap %s: unavailable (%s)\n", name, strerror(errno));
    else printf("cap %s: %llu\n", name, (unsigned long long)c.value);
}

static void connector(int fd, uint32_t id)
{
    struct drm_mode_modeinfo modes[LIMIT] = {0};
    uint32_t encoders[LIMIT] = {0}, properties[LIMIT] = {0};
    uint64_t values[LIMIT] = {0};
    struct drm_mode_get_connector c = {
        .connector_id=id, .count_modes=LIMIT, .modes_ptr=PTR(modes),
        .count_encoders=LIMIT, .encoders_ptr=PTR(encoders),
        .count_props=LIMIT, .props_ptr=PTR(properties), .prop_values_ptr=PTR(values)
    };
    if (query(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c)) {
        printf("connector %u: query failed (%s)\n", id, strerror(errno)); return;
    }
    printf("connector %u type=%u type_id=%u connection=%u encoder=%u size=%ux%u_mm modes=%u\n",
        c.connector_id, c.connector_type, c.connector_type_id, c.connection,
        c.encoder_id, c.mm_width, c.mm_height, c.count_modes);
    /* If counts grew beyond our supplied buffers, the kernel may not fill them. */
    if (c.count_modes <= LIMIT) for (uint32_t i = 0; i < c.count_modes; i++)
        printf("  mode %.32s %ux%u refresh=%u clock_khz=%u flags=0x%x type=0x%x\n",
            modes[i].name, modes[i].hdisplay, modes[i].vdisplay, modes[i].vrefresh,
            modes[i].clock, modes[i].flags, modes[i].type);
    else puts("  mode list exceeds diagnostic limit");
}

static void planes(int fd)
{
    uint32_t ids[LIMIT] = {0};
    struct drm_mode_get_plane_res r = {.plane_id_ptr=PTR(ids), .count_planes=LIMIT};
    if (query(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &r)) {
        printf("legacy plane enumeration: unavailable (%s)\n", strerror(errno)); return;
    }
    printf("legacy planes=%u (no universal/atomic capability was enabled)\n", r.count_planes);
    if (r.count_planes > LIMIT) { puts("plane list exceeds diagnostic limit"); return; }
    for (uint32_t i = 0; i < r.count_planes; i++) {
        uint32_t formats[LIMIT] = {0};
        struct drm_mode_get_plane p = {.plane_id=ids[i], .count_format_types=LIMIT, .format_type_ptr=PTR(formats)};
        if (query(fd, DRM_IOCTL_MODE_GETPLANE, &p)) {
            printf("plane %u: unavailable (%s)\n", ids[i], strerror(errno)); continue;
        }
        printf("plane %u crtc=%u fb=%u possible_crtcs=0x%x formats=%u\n",
            p.plane_id, p.crtc_id, p.fb_id, p.possible_crtcs, p.count_format_types);
        if (p.count_format_types <= LIMIT) for (uint32_t j = 0; j < p.count_format_types; j++) {
            char fourcc[5];
            for (int k = 0; k < 4; k++) {
                unsigned char c = (unsigned char)(formats[j] >> (k*8));
                fourcc[k] = c >= 32 && c < 127 ? (char)c : '?';
            }
            fourcc[4] = 0; printf("  format %s 0x%08x\n", fourcc, formats[j]);
        }
    }
}

int main(void)
{
    const char *path = "/dev/dri/card0";
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { fprintf(stderr, "%s: %s\n", path, strerror(errno)); return 1; }
    puts("READ_ONLY_DRM_QUERY no modeset/master/buffer/mapping operations");
    char name[128] = {0}, description[256] = {0};
    struct drm_version v = {.name=name, .name_len=sizeof name - 1,
                            .desc=description, .desc_len=sizeof description - 1};
    if (query(fd, DRM_IOCTL_VERSION, &v)) printf("driver version: unavailable (%s)\n", strerror(errno));
    else printf("driver %.127s %d.%d.%d description=%.255s\n", name, v.version_major,
        v.version_minor, v.version_patchlevel, description);
    cap(fd, "dumb_buffer", DRM_CAP_DUMB_BUFFER);
    cap(fd, "dumb_preferred_depth", DRM_CAP_DUMB_PREFERRED_DEPTH);
    cap(fd, "dumb_prefer_shadow", DRM_CAP_DUMB_PREFER_SHADOW);
    cap(fd, "prime", DRM_CAP_PRIME);
    uint32_t fbs[LIMIT] = {0}, crtcs[LIMIT] = {0}, connectors[LIMIT] = {0}, encoders[LIMIT] = {0};
    struct drm_mode_card_res r = {.fb_id_ptr=PTR(fbs), .crtc_id_ptr=PTR(crtcs),
        .connector_id_ptr=PTR(connectors), .encoder_id_ptr=PTR(encoders),
        .count_fbs=LIMIT, .count_crtcs=LIMIT, .count_connectors=LIMIT, .count_encoders=LIMIT};
    if (query(fd, DRM_IOCTL_MODE_GETRESOURCES, &r)) {
        printf("KMS resources unavailable: %s\n", strerror(errno)); close(fd); return 2;
    }
    printf("resources fbs=%u crtcs=%u connectors=%u encoders=%u dimensions=%u..%u x %u..%u\n",
        r.count_fbs, r.count_crtcs, r.count_connectors, r.count_encoders,
        r.min_width, r.max_width, r.min_height, r.max_height);
    if (r.count_connectors <= LIMIT) for (uint32_t i=0; i<r.count_connectors; i++) connector(fd, connectors[i]);
    if (r.count_encoders <= LIMIT) for (uint32_t i=0; i<r.count_encoders; i++) {
        struct drm_mode_get_encoder e = {.encoder_id=encoders[i]};
        if (!query(fd, DRM_IOCTL_MODE_GETENCODER, &e))
            printf("encoder %u type=%u crtc=%u possible_crtcs=0x%x\n", e.encoder_id, e.encoder_type, e.crtc_id, e.possible_crtcs);
    }
    if (r.count_crtcs <= LIMIT) for (uint32_t i=0; i<r.count_crtcs; i++) {
        struct drm_mode_crtc c = {.crtc_id=crtcs[i]};
        if (!query(fd, DRM_IOCTL_MODE_GETCRTC, &c))
            printf("crtc %u fb=%u mode_valid=%u mode=%.32s %ux%u position=%u,%u\n",
                c.crtc_id, c.fb_id, c.mode_valid, c.mode.name, c.mode.hdisplay, c.mode.vdisplay, c.x, c.y);
    }
    planes(fd);
    close(fd);
    puts("READ_ONLY_DRM_QUERY_COMPLETE");
    return 0;
}
