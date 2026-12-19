// A profile's low-RAM keys (dm/games/README.md low_ram_place_part_mb, low_ram_img_cache_max_mb, low_ram_app_pool_mb): defaults the Vulkan replay takes only on a device of 12 GB or less, for a
// profile that sets them. One predicate for both (vka_tex.c vka_low_ram): the profile sets one of the keys and MemTotal is at most 12 GiB, the class vka_texlimit.h's
// reserve uses. DM_VK_LOW_RAM=0 turns them off and =1 applies them on any device (an A/B; a profile without the keys still gets nothing). They sit beside the texture cache's
// limit (vka_texlimit.h), not in it: the image cache's key is a ceiling on the limit that rule measures, applied after it (vklr_ceiling), so the rule's RAM, budget and memory
// pressure parts still act below it. DM_VK_IMG_LIMIT_MB and DM_VK_PLACE_PART_MB still replace what they replace. Free of Vulkan: the Mac's unit test
// (dm/host/tests/t_android_lowram.c) checks it
#ifndef VKA_LOWRAM_H
#define VKA_LOWRAM_H
#include <math.h>
#include <stdint.h>
#include "vka_texlimit.h"

#define VKLR_MEM_TOTAL_MAX (12 * 1024 * VKTL_MIB)   // the 12 GB class of vktl_reserve

// Whether the profile's low-RAM keys apply: has = the profile sets one of them; mem_total = MemTotal in bytes (0 = not known: they do not apply);
// force = DM_VK_LOW_RAM (-1 unset, 0 never, 1 on any device)
static inline int vklr_applies(int has, uint64_t mem_total, int force) {
    if (!has || !force) return 0;
    if (force > 0) return 1;
    return mem_total && mem_total <= VKLR_MEM_TOTAL_MAX;
}
// Whether image memory is made of the app's own pages (vka_imgmem.c anon_hint): sw = DM_VK_IMG_ANON (-1 unset), saver = DM_VK_RAM_SAVER. Unset: with RAM saver on the 12 GB class only,
// whose kernel can keep 4 GB for such pages. An 8 GB device has no such part, a 16 GB one has room without it, and it costs about 3 % of the frame rate
static inline int vklr_own_pages(int sw, int saver, uint64_t mem_total) {
    if (sw >= 0) return sw > 0;
    return saver > 0 && mem_total > 10 * 1024 * VKTL_MIB && mem_total <= VKLR_MEM_TOTAL_MAX;
}
// RAM saver: Strong (DM_VK_RAM_SAVER=2; Game settings > RAM saver, the default on a phone of 8 GB or less). The level alone decides, not the device. On top of level 1:
// soft textures on with two levels left out (vka_tex.c soft_on, soft_levels), pools from VKLR_STRONG_PLACE_PART_MB placed by parts, the prewarm pick at
// VKLR_STRONG_PREWARM_PCT of sessions (heavy and mesh recipes stay: vka_pw_saver_keep). Resolution and view distances stay as set by the player.
#define VKLR_STRONG_PLACE_PART_MB 64
#define VKLR_STRONG_PREWARM_PCT 40
static inline int vklr_strong(int saver) { return saver >= 2; }
// Strong's area loads (8 GB imitation, 2026-12-11: closed by Android while a load made 470 MiB of render targets in one frame beside the last area's images).
// A loading screen runs some 240 frames in a few seconds, so the 300-frame keep window held the whole old area and the limit rose to it: the window is
// VKLR_STRONG_KEEP_FRAMES. And before an image of VKLR_STRONG_ROOM_MIN or more is made, uploadable images outside the working set go until its size is free
// (vklr_room_target: never under the working set). What goes is uploaded again when drawn: slower, the same picture
#define VKLR_STRONG_KEEP_FRAMES 60
#define VKLR_STRONG_ROOM_MIN (16 * VKTL_MIB)
// Out of RAM (MemAvailable under VKLR_STRONG_TIGHT_ON, until over VKLR_STRONG_TIGHT_OFF) it is VKLR_STRONG_TIGHT_FRAMES: in Castle Town the 60-frame set was 1.5 GiB over a working
// set of 971 MiB when Android closed the game with 41 MiB left. More texture loading there, and the game goes on
#define VKLR_STRONG_TIGHT_FRAMES 12
#define VKLR_STRONG_TIGHT_ON (350 * VKTL_MIB)
#define VKLR_STRONG_TIGHT_OFF (700 * VKTL_MIB)
static inline int vklr_tight(int saver, int was, uint64_t avail) { return vklr_strong(saver) && avail && avail < (was ? VKLR_STRONG_TIGHT_OFF : VKLR_STRONG_TIGHT_ON); }
static inline int vklr_keep_frames(int saver, int tight, int frames) { int k = tight ? VKLR_STRONG_TIGHT_FRAMES : VKLR_STRONG_KEEP_FRAMES; return vklr_strong(saver) && frames > k ? k : frames; }
// A keep-window switch read with VKS_AT_USE (NAN when unset): the window follows the out-of-RAM state as it changes. VKA_ENV keeps a call site's value until the next
// live "env" line, so a default that follows g_img_tight cannot go through it: until 484 the first read's 60 frames stayed when Strong ran out of RAM (e8v, 2026-12-11)
static inline int vklr_keep_window(double env, int saver, int tight, int frames) { return isnan(env) ? vklr_keep_frames(saver, tight, frames) : (int)env; }
static inline uint64_t vklr_room(int saver, uint64_t new_bytes) { return vklr_strong(saver) && new_bytes >= VKLR_STRONG_ROOM_MIN ? new_bytes : 0; }
static inline uint64_t vklr_room_target(uint64_t total, uint64_t room, uint64_t ws) { uint64_t t = total > room ? total - room : 0; return t > ws ? t : ws; }
// A shadow map of VKLR_STRONG_HALF_MIN texels a side or more is made at half its width and height (Ocarina of Time's 12288x12288, 299 MiB made in one frame of an area load,
// where Android closed the game on 8 GB: 75 MiB). Only a depth-only target of one level, layer and sample that the GPU fills; passes over it halve their viewports and
// scissors (vka_draw.c R.half), shaders read it through the same coordinates. The far shadows are softer
#define VKLR_STRONG_HALF_MIN 8192
static inline int vklr_half_map(int saver, int gpu_depth, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, uint32_t samples) {
    return vklr_strong(saver) && gpu_depth && w >= VKLR_STRONG_HALF_MIN && h >= VKLR_STRONG_HALF_MIN && !(w & 1) && !(h & 1) && levels == 1 && layers == 1 && samples == 1;
}
static inline int vklr_prewarm_pct(int saver) { return vklr_strong(saver) ? VKLR_STRONG_PREWARM_PCT : 12; }
// The size from which pools are placed by parts: the profile's key where it applies (profile_mb, 0 = none), Strong's, the smaller when both; 0 = the host's default
static inline int vklr_place_part_mb(int profile_mb, int saver) {
    int s = vklr_strong(saver) ? VKLR_STRONG_PLACE_PART_MB : 0;
    return profile_mb > 0 && (!s || profile_mb < s) ? profile_mb : s;
}
// The image cache's limit under a ceiling (0 = none): the smaller of the two
static inline uint64_t vklr_ceiling(uint64_t limit, uint64_t ceiling) { return ceiling && limit > ceiling ? ceiling : limit; }

int vka_low_ram(void);                 // the predicate, decided once (vka_tex.c)
int vka_low_ram_place_part_mb(void);   // the profile's low_ram_place_part_mb where the keys apply, else 0
int vka_low_ram_app_pool_mb(void);     // the profile's low_ram_app_pool_mb where the keys apply, else 0 (hle_svc.c app_pool: read at the SDK's start, before Vulkan)
#endif
