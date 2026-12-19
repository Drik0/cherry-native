#pragma once
// ELDEN RING Tarnished Edition 1.0.1: output and 3D scene size, the engine's own frame time table and the guard for Melina's cutscene. From Elden Native 0.26
// (github.com/0xm3trix/elden-native, dm/host/loader.c). Included by loader.c, run from window_apply while the launch image is still writable. Every patch checks the main
// build and the instructions it replaces first; on any difference it logs one [RED] line and leaves the game's own code.
// DM_ER_OUTPUT (720, 900), DM_ER_SCENE (50, 62.5, 75, 87.5, 100; unset keeps the game's dynamic resolution), DM_ER_TIMING (60), DM_ER_CUTSCENE_GUARD (0 turns it off)
// Tarnished Edition 1.0.1 uses a table indexed by flip mode minus four.
// Elden Native's testing found mode 4 as a second limiter. Use mode 5's step for
// both entries only on explicit opt-in. Host pacing remains independent.
// The pack's pool patch (patches.py: pool 1 896 MiB, pool 3 1792 MiB) goes with one texture storage class, as in Elden Native; the game's own pools (2176 and 512 MiB)
// go with the real classes (nvn_tex_storage_class). Both at once overflow pool 1 at world load, so the class follows the pool sizes this pack has
extern int g_nvn_one_tex_class;   // hle_nvn.c
static void elden_pools(module_t *m) {
    if (strcmp(m->build_id, "ae47a0f46afa8322153bc8541855a908") || m->file_image_len < 0x2a69670) return;
    uint32_t pool3 = *(const uint32_t *)(m->base + 0x2a6966c);
    g_nvn_one_tex_class = pool3 != 0x52a4000cu;   // (MOVZ w12, 0x2000 lsl 16: the game's 512 MiB)
    LOG("ER pools: texture pool word %08x, %s", pool3, g_nvn_one_tex_class ? "resized: one storage class" : "the game's own: real storage classes");
}

static void elden_timing(module_t *m) {
    const char *rate = getenv("DM_ER_TIMING");
    if (!rate || strcmp(rate, "60") || strcmp(m->build_id, "ae47a0f46afa8322153bc8541855a908")) return;
    const size_t table = 0x344aa70;
    if (m->file_image_len < table + 40) return;
    uint32_t *steps = (uint32_t *)(m->base + table);
    if (steps[0] != 0x3d088889u || steps[1] != 0x3c888889u || steps[9] != 0x3ccccccdu) {
        LOG("[RED] ER timing: unexpected frame time table, keeping original timings");
        return;
    }
    steps[0] = steps[9] = steps[1];
    LOGQ(boot, "ER timing: modes 4 and 13 use 60 fps instead of 30 and 40");
}

// Tarnished Edition 1.0.1. Apply to the private launch image only. The prepared
// pack and the original game files must remain usable with the default settings.
static void elden_resolution(module_t *m) {
    if (strcmp(m->build_id, "ae47a0f46afa8322153bc8541855a908")) return;
    const char *output = getenv("DM_ER_OUTPUT"), *scene = getenv("DM_ER_SCENE"), *mode = getenv("DM_OPMODE");
    // Handheld draws 1536x864 inside the output and multiplies every scale by 0.8 (main+0x2bcc030 reads the factor, main+0x2a73260 sets it): the constants below
    // drop that factor, right only docked, where it is 1 (the launcher starts this game docked; a DM_OPMODE=0 line set by hand keeps the game's own sizes)
    if (mode && !strcmp(mode, "0") && ((output && *output) || (scene && *scene))) { LOG("[RED] ER resolution: handheld mode, the output and scene sizes are left as the game's"); return; }
    if (output && (!strcmp(output, "720") || !strcmp(output, "900"))) {
        unsigned h = atoi(output), w = h * 16 / 9;
        uint32_t *size = m->size >= 0x4306808 ? (uint32_t *)(m->base + 0x4306800) : NULL;
        if (size && size[0] == 1920 && size[1] == 1080) {
            size[0] = w;
            size[1] = h;
            LOGQ(boot, "ER resolution: output %ux%u", w, h);
        } else LOG("[RED] ER resolution: unrecognized framebuffer defaults");
    }
    if (!scene || !*scene) return;
    // DRS publishes current and historical scale factors together. Keep them
    // consistent so temporal effects and the viewport use the same resolution.
    static const uint32_t expected[] = {0x1e220983, 0x1e210841, 0x1e200840, 0x1e280844, 0x1e290842};
    static const char *const choices[] = {"50", "62.5", "75", "87.5", "100"};
    for (unsigned k = 0; k < sizeof choices / sizeof choices[0]; k++) {
        if (strcmp(scene, choices[k])) continue;
        uint32_t *scale = m->text_end >= 0x2bcc050 + sizeof expected ? (uint32_t *)(m->base + 0x2bcc050) : NULL;
        if (!scale || memcmp(scale, expected, sizeof expected)) {
            LOG("[RED] ER resolution: unrecognized dynamic scale instructions");
            return;
        }
        for (unsigned i = 0; i < sizeof expected / sizeof expected[0]; i++)
            scale[i] = (0x1e2c1000u + k * 0x8000u) | (expected[i] & 31u); // fmov Sd, #scale
        LOGQ(boot, "ER resolution: scene %s%%", choices[k]);
        return;
    }
}
// Melina cutscene skip, 1.0.1. The object at [x9+0x50] can already be
// gone. Take the same clean exit used for a missing parent, before [x8+8].
static void elden_cutscene_guard(module_t *m) {
    const char *guard = getenv("DM_ER_CUTSCENE_GUARD");
    if (guard && !strcmp(guard, "0")) return;
    const size_t start = 0x2be5a9c, done = 0x2be84f0;
    static const uint32_t original[] = {
        0x52998609, 0xf9475908, 0x3940402a, 0xaa0103f3, 0xf9400108,
        0x8b090108, 0xf9400115, 0x394042a9, 0x7100013f, 0x7a401944,
        0x54015160, 0xf9403269, 0xb4015129, 0xf943b519, 0xaa0003f4,
        0xf90277ff, 0xf9402928, 0xf90273ff, 0xf942a816, 0xf940067c, 0xf9400509
    };
    // A second pass reads two such objects. Keep x22 and x24 intact for
    // the existing skip path at 2bf2fb8. The four table loads that used
    // their temporary page bases can use x21 (same page) instead.
    static const struct { uint32_t offset, before, after; } pair[] = {
        {0x2bf29f4, 0x37002e28, 0x37002e28}, // original skip
        {0x2bf29f8, 0xa951a708, 0xa951a708}, // ldp x8, x9, [x24, #0x118]
        {0x2bf2a00, 0x9004d6d5, 0xf9402908}, // ldr x8, [x8, #0x50]
        {0x2bf2a04, 0x9004d6d6, 0xf9402934}, // ldr x20, [x9, #0x50]
        {0x2bf2a08, 0x9004d6d7, 0xb4002d88}, // cbz x8, skip
        {0x2bf2a0c, 0x9004d6d8, 0xb4002d74}, // cbz x20, skip
        {0x2bf2a10, 0x9004d6da, 0x9004d6da}, // adrp x26
        {0x2bf2a18, 0xf9402908, 0x9004d6d5}, // adrp x21
        {0x2bf2a1c, 0xf9402934, 0x9004d6d7}, // adrp x23
        {0x2bf2a28, 0xf9400509, 0xf9400509}, // ldr x9, [x8, #8]
        {0x2bf2a70, 0xf94232c5, 0xf94232a5},
        {0x2bf2a78, 0xf9428b07, 0xf9428aa7},
        {0x2bf2a90, 0xf9400688, 0xf9400688}, // ldr x8, [x20, #8]
        {0x2bf2ad8, 0xf94232c5, 0xf94232a5},
        {0x2bf2ae0, 0xf9428b07, 0xf9428aa7},
        {0x2bf2af0, 0xa94adbf8, 0xa94adbf8}, // restore x24 and x22
        {0x2bf2fb8, 0xf9406f08, 0xf9406f08}, // skip: ldr x8, [x24, #0xd8]
    };
    if (strcmp(m->build_id, "ae47a0f46afa8322153bc8541855a908") ||
        m->text_end < 0x2bf2fbc || m->file_image_len < 0x2bf2fbc) return;
    for (size_t i = 0; i < sizeof pair / sizeof pair[0]; ++i) {
        if (*(uint32_t *)(m->base + pair[i].offset) != pair[i].before) {
            LOG("[RED] ER cutscene: unexpected pair instructions, skipping guards");
            return;
        }
    }
    uint32_t *p = (uint32_t *)(m->base + start);
    if (memcmp(p, original, sizeof original) ||
        *(uint32_t *)(m->base + done) != 0x911c43ff) {
        LOG("[RED] ER cutscene: unexpected instructions, skipping guard");
        return;
    }
    // Fold the low 0xc30 of the 0xcc30 table offset into both loads.
    // This frees one instruction without a trampoline. Relocate both exits.
    memcpy(p, original + 1, 16 * sizeof *p);
    p[4]  = 0x91403108; // add x8, x8, #0xc, lsl #12
    p[5]  = 0xf9461915; // ldr x21, [x8, #0xc30]
    p[9]  = original[10] + 0x20; // b.eq done
    p[11] = original[12] + 0x20; // cbz x9, done
    p[12] = 0xf949cd19; // ldr x25, [x8, #0x1398]
    p[16] = 0xb4000008u | (uint32_t)((done - (start + 16 * 4)) / 4 << 5); // cbz x8, done
    for (size_t i = 0; i < sizeof pair / sizeof pair[0]; ++i)
        *(uint32_t *)(m->base + pair[i].offset) = pair[i].after;
    LOGQ(boot, "ER cutscene: single and paired object guards active");
}
