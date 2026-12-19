// A draw that changes nothing (DM_VK_DEAD_DRAWS, vka_draw.c dead_draw): it writes no colour, depth or stencil of the bound targets. Games draw such boxes only to count
// the samples they would cover; with occlusion queries off (DM_VK_OCCLUSION=0: every report writes 1) nothing reads that count. The caller also asks that no query
// counts, no shader writes memory and nothing is captured. Plain C, no Vulkan, so the unit test (dm/host/tests/t_android_deaddraw.c) feeds it states
#pragma once
#include <stdint.h>

typedef struct {
    uint32_t bound;      // a bit per colour target bound
    uint32_t chmask;     // NVN's channel mask: 4 bits per target, set = written
    uint32_t fout;       // a bit per target the pixel shader writes (0 with no pixel shader)
    int depth;           // a depth-stencil target is bound
    int dt, dw, st;      // depth test, depth write, stencil test (a depth write needs its test on)
    uint32_t wmask[2];   // stencil write masks, front and back
} vkdd_state;

static inline int vkdd_writes_targets(const vkdd_state *s) {
    for (uint32_t c = 0; c < 8; c++) if ((s->bound & s->fout) >> c & 1 && s->chmask >> 4 * c & 0xf) return 1;
    return s->depth && ((s->dt && s->dw) || (s->st && (s->wmask[0] || s->wmask[1])));
}
