// SPDX-License-Identifier: MIT
// Planes to RGBA, one output pixel per call. The same code runs on the GPU
// (convert.cu, compiled to PTX) and in the tests' stand-in driver.
#pragma once
#include <stdint.h>

typedef struct az_convert {
    uint64_t luma, chroma, alpha;  // device addresses, alpha 0 when opaque
    uint64_t surface;              // CUDA surface of the output texture
    int32_t width, height;
    int32_t stride;                // padded luma width
    int32_t alpha_pitch;           // in samples, rows top first
    int32_t half_x, centre;        // 4:2:2, and chroma between the two samples
    int32_t flip, premultiply, format;  // format as in az_params
    int32_t reserved;
    float ys, yo, cs, co;          // code scales and offsets
    float rv, gu, gv, bu;
} az_convert;

#ifdef __CUDA__
#define AZ_FN static inline __attribute__((device, always_inline))
#else
#define AZ_FN static inline
#endif

AZ_FN float az_clamp(float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }

// Fills c[4] with R, G, B, A for the pixel at (x, y), top row first.
AZ_FN void az_convert_pixel(const az_convert *p, int x, int y, float *c) {
    const uint16_t *luma = (const uint16_t *) p->luma, *chroma = (const uint16_t *) p->chroma;
    const int row = y & 7, band = y >> 3;
    const float Y = luma[(band * p->stride + x) * 8 + row] * p->ys - p->yo;
    float u, v;
    if (!p->half_x) {
        const uint16_t *q = chroma + ((band * p->stride + x) * 8 + row) * 2;
        u = q[0], v = q[1];
    } else {
        const int cw = (p->width + 1) >> 1, base = band * (p->stride >> 1);
        // Left-sited: even pixels sit on a sample, odd ones halfway.
        const int i = x >> 1;
        const int a = p->centre && !(x & 1) ? (i > 0 ? i - 1 : 0) : i;
        const int b = p->centre && !(x & 1) ? i : (i + 1 < cw ? i + 1 : cw - 1);
        const float t = p->centre ? ((x & 1) ? .25f : .75f) : ((x & 1) ? .5f : 0.f);
        const uint16_t *q = chroma + ((base + a) * 8 + row) * 2, *r = chroma + ((base + b) * 8 + row) * 2;
        u = q[0] + (r[0] - q[0]) * t;
        v = q[1] + (r[1] - q[1]) * t;
    }
    u = u * p->cs - p->co;
    v = v * p->cs - p->co;
    c[0] = Y + p->rv * v;
    c[1] = Y - p->gu * u - p->gv * v;
    c[2] = Y + p->bu * u;
    c[3] = 1.f;
    if (p->alpha) {
        c[3] = ((const uint16_t *) p->alpha)[(int64_t) y * p->alpha_pitch + x] * (1.f / 65535.f);
        if (p->premultiply) c[0] *= c[3], c[1] *= c[3], c[2] *= c[3];
    }
}
