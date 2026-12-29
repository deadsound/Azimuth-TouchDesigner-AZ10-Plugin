// SPDX-License-Identifier: MIT
// clang -x cuda --cuda-device-only -nogpuinc -nogpulib, see make-ptx.sh
#include "convert.h"
#define SREG(name) ({ int v; __asm__("mov.u32 %0, %%" name ";" : "=r"(v)); v; })

extern "C" __attribute__((global)) void az_to_surface(az_convert p) {
    const int x = SREG("ctaid.x") * SREG("ntid.x") + SREG("tid.x"), y = SREG("ctaid.y") * SREG("ntid.y") + SREG("tid.y");
    if (x >= p.width || y >= p.height) return;
    float c[4];
    az_convert_pixel(&p, x, y, c);
    const int to = p.flip ? p.height - 1 - y : y;
    if (p.format == 1) {
        unsigned short h[4];
        for (int i = 0; i < 4; ++i) {
            __asm__("{ .reg .f16 t; cvt.rn.f16.f32 t, %1; mov.b16 %0, t; }" : "=h"(h[i]) : "f"(c[i]));
        }
        __asm__ __volatile__("sust.b.2d.v4.b16.trap [%0, {%1, %2}], {%3, %4, %5, %6};" ::
                             "l"(p.surface), "r"(x * 8), "r"(to), "h"(h[0]), "h"(h[1]), "h"(h[2]), "h"(h[3]));
    } else if (p.format == 2) {
        unsigned short b[4];
        for (int i = 0; i < 4; ++i) b[i] = (unsigned short) (az_clamp(c[i]) * 255.f + .5f);
        __asm__ __volatile__("sust.b.2d.v4.b8.trap [%0, {%1, %2}], {%3, %4, %5, %6};" ::
                             "l"(p.surface), "r"(x * 4), "r"(to), "h"(b[2]), "h"(b[1]), "h"(b[0]), "h"(b[3]));
    } else {
        unsigned short w[4];
        for (int i = 0; i < 4; ++i) w[i] = (unsigned short) (unsigned) (az_clamp(c[i]) * 65535.f + .5f);
        __asm__ __volatile__("sust.b.2d.v4.b16.trap [%0, {%1, %2}], {%3, %4, %5, %6};" ::
                             "l"(p.surface), "r"(x * 8), "r"(to), "h"(w[0]), "h"(w[1]), "h"(w[2]), "h"(w[3]));
    }
}
