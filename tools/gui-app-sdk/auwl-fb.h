/* auwl-fb.h — framebuffer view shared by auwl.h and auwl-draw.h (AU8000 GUI SDK). */
#ifndef AUWL_FB_H
#define AUWL_FB_H
#include <stdint.h>

/* px[y * stride + x], 0xAARRGGBB, drawn opaque. stride is in pixels. */
struct auwl_fb {
    uint32_t *px;
    int width, height, stride;
};

#endif
