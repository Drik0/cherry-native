// A profile's low-RAM keys (dm/gfx/vk_android/vka_lowram.h): they apply only for a profile that sets them and a MemTotal of 12 GiB or less (the texture cache's 12 GB
// class, vka_texlimit.h), not when MemTotal is unknown; DM_VK_LOW_RAM=0 turns them off and =1 applies them on any device, never for a profile without them; the image
// cache's ceiling only lowers the measured limit
#include <stdio.h>
#include "../../gfx/vk_android/vka_lowram.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define MIB VKTL_MIB
#define GIB (1024 * MIB)

static void strong_checks(void) {   // RAM saver: Strong is the level alone (DM_VK_RAM_SAVER=2); 1 and 0 keep what they had
    CHECK(!vklr_strong(0) && !vklr_strong(1) && vklr_strong(2) && vklr_strong(3), "Strong is level 2 or more");
    CHECK(vklr_keep_frames(1, 0, 300) == 300 && vklr_keep_frames(2, 0, 300) == VKLR_STRONG_KEEP_FRAMES && vklr_keep_frames(2, 0, 30) == 30 && vklr_keep_frames(2, 1, 300) == VKLR_STRONG_TIGHT_FRAMES && vklr_tight(2, 0, 300 * VKTL_MIB) && vklr_tight(2, 1, 600 * VKTL_MIB) && !vklr_tight(2, 0, 600 * VKTL_MIB) && !vklr_tight(1, 0, 1) && !vklr_tight(2, 0, 0), "Strong: a shorter keep window, never a longer one");
    CHECK(vklr_keep_window(NAN, 2, 0, 300) == VKLR_STRONG_KEEP_FRAMES && vklr_keep_window(NAN, 2, 1, 300) == VKLR_STRONG_TIGHT_FRAMES && vklr_keep_window(NAN, 1, 1, 300) == 300 &&
          vklr_keep_window(90, 2, 1, 300) == 90, "an unset keep window follows the out-of-RAM state each read; a set one stays");
    CHECK(!vklr_room(1, 299 * VKTL_MIB) && !vklr_room(2, 8 * VKTL_MIB) && vklr_room(2, 299 * VKTL_MIB) == 299 * VKTL_MIB, "room is made on Strong for large images only");
    CHECK(vklr_room_target(1367 * VKTL_MIB, 299 * VKTL_MIB, 131 * VKTL_MIB) == 1068 * VKTL_MIB && vklr_room_target(400 * VKTL_MIB, 299 * VKTL_MIB, 131 * VKTL_MIB) == 131 * VKTL_MIB &&
          vklr_room_target(100 * VKTL_MIB, 299 * VKTL_MIB, 0) == 0, "the image's size comes out of the cache, never out of the working set");
    CHECK(vklr_half_map(2, 1, 12288, 12288, 1, 1, 1) && !vklr_half_map(1, 1, 12288, 12288, 1, 1, 1) && !vklr_half_map(2, 0, 12288, 12288, 1, 1, 1) &&
          !vklr_half_map(2, 1, 4096, 4096, 1, 1, 1) && !vklr_half_map(2, 1, 12288, 12288, 1, 2, 1), "only Strong halves a shadow map, and only a huge plain one");
    CHECK(vklr_prewarm_pct(1) == 12 && vklr_prewarm_pct(2) == VKLR_STRONG_PREWARM_PCT, "the prewarm pick's share of sessions by level");
    CHECK(vklr_place_part_mb(0, 1) == 0 && vklr_place_part_mb(128, 1) == 128, "level 1: the profile's part size or the host's default");
    CHECK(vklr_place_part_mb(0, 2) == VKLR_STRONG_PLACE_PART_MB && vklr_place_part_mb(128, 2) == VKLR_STRONG_PLACE_PART_MB && vklr_place_part_mb(32, 2) == 32, "Strong: its part size unless the profile's is smaller");
}
int main(void) {
    strong_checks();
    vktl_cfg fix = vktl_cfg_default(), off = vktl_cfg_default(); off.psi = 0;   // DM_VK_IMG_PSI=0: the build before the pressure rule
    // The threshold is the texture cache's 12 GB class: the reserve is an eighth there while the system stalls on memory (vka_texlimit.h vktl_reserve)
    CHECK(VKLR_MEM_TOTAL_MAX == 12 * GIB, "threshold %llu", (unsigned long long)VKLR_MEM_TOTAL_MAX);
    CHECK(vktl_reserve(VKLR_MEM_TOTAL_MAX, &fix, 1) == VKLR_MEM_TOTAL_MAX / 8 && vktl_reserve(VKLR_MEM_TOTAL_MAX + 4096, &fix, 1) != (VKLR_MEM_TOTAL_MAX + 4096) / 8, "same class as vktl_reserve");
    // Unset DM_VK_LOW_RAM: by MemTotal
    CHECK(vklr_applies(1, 11265 * MIB, -1), "an 11 GiB device (AYN Thor)");
    CHECK(vklr_applies(1, 12 * GIB, -1), "exactly 12 GiB");
    CHECK(!vklr_applies(1, 12 * GIB + 4096, -1), "just over 12 GiB");
    CHECK(!vklr_applies(1, 15433 * MIB, -1), "a 16 GB device (OnePlus Pad 3)");
    CHECK(!vklr_applies(1, 0, -1), "MemTotal not known");
    CHECK(!vklr_applies(0, 8 * GIB, -1), "a profile without the keys");
    // DM_VK_LOW_RAM
    CHECK(!vklr_applies(1, 8 * GIB, 0), "=0 on a small device");
    CHECK(vklr_applies(1, 15433 * MIB, 1), "=1 on a 16 GB device");
    CHECK(vklr_applies(1, 0, 1), "=1 with MemTotal not known");
    CHECK(!vklr_applies(0, 8 * GIB, 1), "=1 for a profile without the keys");
    // A profile with only low_ram_app_pool_mb has the keys (vka_tex.c vka_low_ram: has counts all three); the same predicate decides it (hle_svc.c app_pool)
    CHECK(vklr_applies(1, 11265 * MIB, -1) && !vklr_applies(1, 15433 * MIB, -1) && vklr_applies(1, 15433 * MIB, 1), "the application pool key on 11 GiB, 16 GB, 16 GB with =1");
    // Image memory of the app's own pages (DM_VK_IMG_ANON): with RAM saver on the 12 GB class alone, unless the switch says
    CHECK(vklr_own_pages(-1, 1, 11203 * MIB) && vklr_own_pages(-1, 2, 11265 * MIB), "RAM saver on a 12 GB device");
    CHECK(!vklr_own_pages(-1, 0, 11203 * MIB), "a 12 GB device without RAM saver");
    CHECK(!vklr_own_pages(-1, 1, 7400 * MIB) && !vklr_own_pages(-1, 1, 15255 * MIB) && !vklr_own_pages(-1, 1, 0), "RAM saver on 8 GB, on 16 GB, MemTotal not known");
    CHECK(vklr_own_pages(1, 0, 15255 * MIB) && !vklr_own_pages(0, 1, 11203 * MIB), "the switch decides");
    // The ceiling
    CHECK(vklr_ceiling(4300 * MIB, 1024 * MIB) == 1024 * MIB, "a measured limit above the ceiling");
    CHECK(vklr_ceiling(700 * MIB, 1024 * MIB) == 700 * MIB, "a measured limit below it (memory pressure) stays");
    CHECK(vklr_ceiling(4300 * MIB, 0) == 4300 * MIB, "no ceiling");
    // With the measured rule: a Thor-like 11 GiB device, 4 GiB available, 1.4 GiB of images; under pressure the rule goes below the ceiling
    vktl_in in = {.mem_total = 11265 * MIB, .mem_avail = 4 * GIB, .img_bytes = 1400 * MIB, .psi_some10 = -1};
    CHECK(vklr_ceiling(vktl_limit(&in, &fix, 0), 1024 * MIB) == 1024 * MIB, "the ceiling holds over the measured %llu MiB", (unsigned long long)(vktl_limit(&in, &fix, 0) >> 20));
    in.img_bytes = 900 * MIB; in.ws_bytes = 700 * MIB; in.psi_some10 = 30.0;
    CHECK(vklr_ceiling(vktl_limit(&in, &fix, 1), 1024 * MIB) == 900 * MIB - (900 * MIB - 700 * MIB) / VKTL_PSI_STEP, "pressure gives back an eighth of what is not the working set, under the ceiling");
    CHECK(vklr_ceiling(vktl_limit(&in, &off, 1), 1024 * MIB) == 1024 * MIB, "with the pressure term off the measured rule is upstream's, and the ceiling holds it");
    if (!fails) printf("t_android_lowram: ok\n");
    return fails != 0;
}
