// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>

// The default graph accepts both game hooks. A 720p context has a tighter bound.
enum { L4_MIN_RENDER_W = 426u, L4_MIN_RENDER_H = 240u, L4_OUT_W = 1920u, L4_OUT_H = 1080u };

static inline int f4_render_size(uint32_t w, uint32_t h) {
    return w >= L4_MIN_RENDER_W && h >= L4_MIN_RENDER_H && w <= L4_OUT_W && h <= L4_OUT_H;
}

// Shader pitches, graph dimensions, tensor offsets and pass grids form one ABI.
// Both tiers have a one-pixel halo and 16 channels. Each slot holds two
// temporary tensors and a page-aligned result.
typedef struct {
    uint32_t w, h, plane, output, stride;
    uint32_t tensor[9][4], groups[11][2];
} F4Layout;

static inline uint32_t f4_div_up(uint32_t n, uint32_t d) { return (n + d - 1u) / d; }

static inline F4Layout f4_layout(int small) {
    uint32_t w = small ? 1280u : L4_OUT_W, h = small ? 720u : L4_OUT_H;
    uint32_t x = w / 2, y = h / 2, a = x / 2, b = y / 2;
    uint32_t plane = (x + 2) * (y + 2) * 16;
    uint32_t output = f4_div_up(2 * plane, 4096) * 4096;
    uint32_t halo = f4_div_up(2 * (x + y + 2), 32);
    uint32_t half = f4_div_up(2 * (a + b + 2), 32);
    return (F4Layout){
        .w = w, .h = h, .plane = plane, .output = output,
        .stride = f4_div_up(output + plane, 4096) * 4096,
        .tensor = {{x,y}, {w,h}, {x,y}, {a,b}, {a,b}, {x,y}, {w,h}, {w,h}, {w,h}},
        // Exposure uses the render size, not the output grid.
        .groups = {{0,0}, {f4_div_up(x,8),f4_div_up(y,8)}, {halo,1}, {x/32,y/4},
                   {halo,1}, {half,1}, {f4_div_up(a,64),b}, {half,1},
                   {f4_div_up(a,64),b}, {halo,1}, {f4_div_up(x,16),f4_div_up(y,16)}}
    };
}

static inline int f4_small_target(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh) {
    return ow == 1280 && oh == 720 && rw <= ow && rh <= oh && f4_render_size(rw, rh);
}
