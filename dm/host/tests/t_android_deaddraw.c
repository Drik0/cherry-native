// Draws that change nothing (dm/gfx/vk_android/vka_deaddraw.h; vka_draw.c dead_draw, DM_VK_DEAD_DRAWS): any colour, depth or stencil write keeps the draw
#include "../../gfx/vk_android/vka_deaddraw.h"
#include <stdio.h>

static int g_fail;
#define CHECK(c, what) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, what); } } while (0)

// An occlusion box: one colour target with its channels masked off, a depth target tested and not written
static const vkdd_state g_box = {.bound = 1, .chmask = 0, .fout = 1, .depth = 1, .dt = 1};

int main(void) {
    vkdd_state s = g_box; CHECK(!vkdd_writes_targets(&s), "a box with colour and depth masked off writes nothing");
    s = g_box; s.chmask = 0xfffffff0u; CHECK(!vkdd_writes_targets(&s), "channels of targets that are not bound do not count");
    s = g_box; s.chmask = 8; CHECK(vkdd_writes_targets(&s), "one channel (alpha) of a bound target is a write");
    s = g_box; s.chmask = 0xf; s.fout = 0; CHECK(!vkdd_writes_targets(&s), "a shader with no output writes no colour");
    s = g_box; s.bound = 0x80; s.fout = 0x80; s.chmask = 0x10000000u; CHECK(vkdd_writes_targets(&s), "target 7's red channel is a write");
    s = g_box; s.dw = 1; CHECK(vkdd_writes_targets(&s), "a depth write is a write");
    s = g_box; s.dw = 1; s.dt = 0; CHECK(!vkdd_writes_targets(&s), "no depth is written with the depth test off");
    s = g_box; s.dw = 1; s.depth = 0; CHECK(!vkdd_writes_targets(&s), "no depth is written with no depth target");
    s = g_box; s.st = 1; s.wmask[1] = 1; CHECK(vkdd_writes_targets(&s), "a back-face stencil mask is a write");
    s = g_box; s.st = 1; CHECK(!vkdd_writes_targets(&s), "a stencil test that writes no bits is no write");
    s = g_box; s.wmask[0] = 0xff; CHECK(!vkdd_writes_targets(&s), "no stencil is written with its test off");
    printf("%s: t_android_deaddraw\n", g_fail ? "FAIL" : "ok"); return g_fail != 0;
}
