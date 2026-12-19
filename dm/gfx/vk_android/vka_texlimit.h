// The texture cache's size and eviction policy (vka_tex.c vka_tex_prune_locked), free of Vulkan so the Mac's unit test (dm/host/tests/t_android_texlimit.c) can check it.
// The limit is the most image memory the device can hold without pushing the game or the system out of RAM, measured, not guessed: the images' own bytes plus what the
// process could still allocate (the smaller of Android's MemAvailable less a reserve and the image heap's budget, VK_EXT_memory_budget, less what else uses that heap), never
// under a floor, and no more than what is not the working set while the system stalls on memory (vktl_pressure_limit). DM_VK_IMG_LIMIT_MB, when set, replaces it, working
// set and guard too. Eviction is least recently used first and never takes an image used in the current or the previous frame: when
// everything over the limit is in use the cache stays over it (a working set larger than the limit would otherwise be uploaded again every frame: the thrash
// docs/reference/memory.md "Texture cache thrash" describes)
#ifndef VKA_TEXLIMIT_H
#define VKA_TEXLIMIT_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define VKTL_MIB (1ull << 20)
// A miss can occur after the pool set has been bound. Ordered pruning runs only at prepare.
static inline int vktl_prune_here(int ordered, int prepare) { return prepare || !ordered; }
static inline uint64_t vktl_after_write(uint64_t last, uint64_t recording, uint64_t reserved) {
    if (!last) last = reserved + 1;   // same fallback as unref_locked
    if (last < reserved) last = reserved;
    return last < recording ? recording : last;
}

enum { VKTL_KEEP_FRAMES = 2,      // an image used in the current or the previous frame stays
       VKTL_WS_FRAMES = 8,        // an image used in this frame or the VKTL_WS_FRAMES before it is the scene's working set: the pressure policy never takes it back
       VKTL_GPU_FRAMES = 120 };   // minimum unused frames for a GPU-written image, even under pressure or at an area load
#define VKTL_FLOOR (512 * VKTL_MIB)
#define VKTL_SAVER_KEEP_FRAMES 300
#define VKTL_12GB (12 * 1024 * VKTL_MIB)   // the 12 GB class: the reserve rules below treat MemTotal at or under this differently

typedef struct {
    uint64_t mem_total, mem_avail;     // /proc/meminfo MemTotal and MemAvailable (0 = not known)
    uint64_t heap_size;                // the image memory type's heap (0 = not known)
    uint64_t heap_budget, heap_usage;  // VK_EXT_memory_budget for that heap (budget 0 = not available)
    uint64_t img_bytes;                // the cache's own image bytes now (part of mem_total - mem_avail and of heap_usage)
    uint64_t ws_bytes;                 // the bytes of the images of the working set (the scene's, which evicting only uploads again)
    double psi_some10;                 // /proc/pressure/memory "some avg10": the share of the last 10 s some task stalled on memory, in percent (< 0 = not known)
    uint64_t fb_bytes;                 // the file-backed pools' bytes (DM_MEM_FILEBACK; vktl_fb_counted), 0 = none or DM_VK_IMG_FB_AVAIL=0
    uint64_t recent_bytes;             // bytes used within the policy's keep window (vktl_keep_set or vktl_saver_keep), 0 = not measured
    uint64_t saver_budget;             // the RAM saver's process budget, 0 when off
    uint64_t process_total;            // RssAnon + VmSwap + GPU memory (cache_allocated if GPU usage is unknown)
    uint64_t cache_allocated;          // allocated image memory, including free block space and deferred frees
} vktl_in;

// The memory-pressure policy (Linux PSI): Android's lmkd kills the foreground game by how long tasks stall on memory, not by how much is free, so the cache follows it too.
//   DM_VK_IMG_PSI = 0  no pressure term (the cache answers to RAM and the heap budget only, with the reserve the build before this rule used)
//   DM_VK_IMG_PSI = 1  the policy below (the default)
// From hold percent of the last 10 s stalled the reserve grows on the 12 GB class (the RAM rule's own cap on growth) and from shrink percent the cache gives back an eighth of
// what is not the working set at each limit update, never under the working set or the floor. Both marks are hysteresis (ease is the way back out), so a spike does not flap the limit:
//   hold 10 % / ease 3 %   a phone that is merely busy (reclaiming page cache, writing swapped pages) sits below the enter mark; the exit mark, plus some RAM actually free
//                          again, is what lets a cache that gave RAM back take it again instead of entering pressure a second time at once
//   shrink 25 %            an eighth back is a change of a few hundred MiB at these sizes; a cache that is genuinely in the way of the system is worth that, and
//                          below 25 % the system is reclaiming what it can and taking the cache's working set away costs more stall than it saves
// The measured PSI of the phone sets these (the `image cache pressure` diagnostic line); they are env-tunable (DM_VK_IMG_PSI_HOLD / _EASE / _SHRINK, percent)
#define VKTL_PSI_HOLD 10.0
#define VKTL_PSI_EASE 3.0
#define VKTL_PSI_SHRINK 25.0
enum { VKTL_PSI_STEP = 8 };          // give back at most an eighth of what is not the working set in one update

// The switches: DM_VK_IMG_RESERVE_MB picks the RAM reserve's rule, DM_VK_IMG_PSI the pressure policy, and the three marks the policy's thresholds
typedef struct { int mb; int psi; double hold, ease, shrink; int saver; int deficit; } vktl_cfg;   // saver: DM_VK_RAM_SAVER (Game settings > RAM saver: 1; 2 from older settings, the same), below; deficit: DM_VK_IMG_DEFICIT (vktl_limit: 1 on, 0 off, -1 the default: on while vktl_fb_counted)
static inline vktl_cfg vktl_cfg_default(void) { vktl_cfg c = {0, 1, VKTL_PSI_HOLD, VKTL_PSI_EASE, VKTL_PSI_SHRINK, 0, -1}; return c; }
// The values an env switch gave, made safe: a mark that is not a finite positive percent, or an ease mark at or above the hold mark, would press and ease on the same
// reading and flap the cache at every update, so the default fills in for it (the thrashed cache is worse than the mark the player asked for). DM_VK_IMG_PSI has two
// policies, 0 and 1, and anything else is the default's
static inline int vktl_mark_ok(double v) { return v > 0.0 && v < 1e9; }   // (NaN and infinity fail both comparisons)
static inline vktl_cfg vktl_cfg_check(vktl_cfg c) {
    if (c.psi != 0 && c.psi != 1) c.psi = 1;
    if (!vktl_mark_ok(c.hold)) c.hold = VKTL_PSI_HOLD;
    if (!vktl_mark_ok(c.ease)) c.ease = VKTL_PSI_EASE;
    if (!vktl_mark_ok(c.shrink)) c.shrink = VKTL_PSI_SHRINK;
    if (c.ease >= c.hold) { c.hold = VKTL_PSI_HOLD; c.ease = VKTL_PSI_EASE; }
    return c;
}

static inline uint64_t vktl_sub(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }
// What RAM keeps free for the game's own growth, the rest of the process and the system.
//   DM_VK_IMG_RESERVE_MB > 0   that many MiB
//   DM_VK_IMG_RESERVE_MB = 0   adaptive (the default): a 32nd, at least 512 MiB, and an eighth on a device of 12 GB or less while the system stalls on memory
//                              (pressed, vktl_psi_update). The eighth is the protection the 12 GB class needs from lmkd; while the system is not stalling it costs the
//                              cache nothing, and a cache made to give back an eighth of a 12 GB phone's RAM to a reserve nothing was asking for evicts and re-uploads the
//                              scene's textures instead (the regression this rule fixes)
// The small reserve is right on purpose: Android keeps MemAvailable low while it has cached apps and compressed swap to give (Mario Kart World runs at 0.7-1 GB of
// it on a 16 GB phone), so a larger reserve would put a game that fits over the limit. With DM_VK_IMG_PSI=0 nothing tells the reserve when the system stalls, so the
// eighth is permanent on that class, as it was before this rule: turning the pressure term off gives the build before it, not a third shape
static inline uint64_t vktl_reserve(uint64_t mem_total, const vktl_cfg *c, int pressed) {
    uint64_t small = mem_total / 32; if (small < 512 * VKTL_MIB) small = 512 * VKTL_MIB;
    if (c->mb > 0) return (uint64_t)c->mb << 20;
    // RAM saver (DM_VK_RAM_SAVER) does NOT change the reserve: a permanent eighth took the cache's headroom on a phone whose MemAvailable is low by design (Android keeps cached apps
    // and zram: 2 GiB of 15 on the test phone), so the limit fell to the images the cache already held and the scene thrashed (OoT castle, 0.1-0.4 fps). The saver's protection
    // comes from its process budget (vktl_saver_cap) and soft textures; the usual pressure rule raises the reserve while the system stalls
    // With the pressure term off, the rule that was there before this one, verbatim: the eighth on the class with no floor on it (a 3 GiB device kept 384 MiB)
    if (!c->psi) return mem_total && mem_total <= VKTL_12GB ? mem_total / 8 : small;
    // What keeps lmkd away where the game itself needs nearly all the RAM the system leaves (Ocarina of Time on an Odin 2 Portal, 11 GiB: the images grew to 3.2 GiB
    // without one prune while MemAvailable stayed above 512 MiB, and lmkd killed the game)
    if (pressed && mem_total && mem_total <= VKTL_12GB) { uint64_t big = mem_total / 8; if (big > small) return big; }
    return small;
}
// The file-backed pools (DM_MEM_FILEBACK) are the game's own memory, but their pages are page cache, which MemAvailable counts as free. On the AYN Thor (15 GiB,
// 2026-12-06) Ocarina of Time's 3.0 GiB of texture pools beside ~2.5 GiB of MemAvailable kept the limit 2 GiB over the images: nothing was evicted in 13 min, 1.5 GiB of
// images sat unused while the kernel dropped half the pools and swapped the heap, and the game read them back at 2,000-3,000 major faults a frame (the hitches; in the
// background lmkd ended it). So the RAM rule (vktl_limit only: the pressure hysteresis, DM_VK_IMG_HOLD and the GPU-written gate keep MemAvailable as it is) takes them
// off MemAvailable, and the deficit rule gives back the shortfall unless DM_VK_IMG_DEFICIT=0. Only once they are at least the reserve: every game has shader-code pools
// file-backed by default, a few MiB, and a phone whose MemAvailable is low by design (Mario Kart World at 0.7-1 GB) must not have its cache ratcheted down for them.
// The shipped policy only (DM_VK_IMG_PSI=1): DM_VK_IMG_PSI=0 stays the build before the pressure rule
static inline int vktl_fb_counted(const vktl_in *in, const vktl_cfg *c) { return c->psi == 1 && in->fb_bytes && in->mem_total && in->fb_bytes >= vktl_reserve(in->mem_total, c, 0); }
// What the deficit rule and the prune keep (the limit's floor in vktl_limit; the prune's target and guard in vka_tex.c): the working set (VKTL_WS_FRAMES), and while
// the deficit is on only for the file-backed pools (DM_VK_IMG_DEFICIT -1), every image used in the last DM_VK_IMG_KEEP_FRAMES frames too. Down to the 8-frame working
// set the cache evicted what the scene drew again within seconds: on the AYN Thor (aw311, Ocarina of Time in Zora's Domain) 7,000 images, 33 GB, were made and evicted
// every 30 s, at 180-240 ms a frame. What the pools need comes only out of images the scene has not drawn for that long
static inline uint64_t vktl_keep_set(const vktl_in *in, const vktl_cfg *c) {
    return c->deficit < 0 && vktl_fb_counted(in, c) && in->recent_bytes > in->ws_bytes ? in->recent_bytes : in->ws_bytes;
}
// The same per image (the prune's candidates, vka_tex.c): while the keep set is on, an image used in the last keep_frames frames is not a candidate either. Otherwise
// images the prune cannot take (GPU-written, held), which count in the cache's bytes but not in recent_bytes, would make it take recent uploadable ones to reach its target.
// vktl_keep_frames: the frames that apply now (0 = only the working set's VKTL_WS_FRAMES, as before)
static inline uint64_t vktl_keep_frames(const vktl_in *in, const vktl_cfg *c, int frames) { return frames > 0 && c->deficit < 0 && vktl_fb_counted(in, c) ? (uint64_t)frames : 0; }
static inline int vktl_skip_keep(uint64_t keep_frames, uint64_t cur_frame, uint64_t last_frame) {
    return keep_frames && last_frame && cur_frame >= last_frame && cur_frame - last_frame <= keep_frames;
}
static inline int vktl_saver_keep_frames(int frames) { return frames > VKTL_WS_FRAMES ? frames : VKTL_WS_FRAMES + 1; }
enum { VKTL_GONE_BITS = 12, VKTL_GONE_N = 1 << VKTL_GONE_BITS, VKTL_SHIELD_WINDOW = 1800 };   // (the gone table and window: "Images the saver evicted" below)
// The shared prune checks fences, references and pool slots separately.
// recurs: the image was made again soon after the saver evicted its texture (vktl_gone_* below); it is a candidate only once unused for VKTL_SHIELD_WINDOW frames
static inline int vktl_saver_candidate(uint64_t keep_frames, uint64_t cur_frame, uint64_t last_frame, uint64_t bytes,
                                      int holds, int gpu_owned, int is_video, int recurs) {
    uint64_t keep = recurs && keep_frames < VKTL_SHIELD_WINDOW ? VKTL_SHIELD_WINDOW : keep_frames;
    return bytes && !holds && !gpu_owned && !is_video && !vktl_skip_keep(keep, cur_frame, last_frame);
}
// Images the saver evicted that come back (vka_tex.c saver_recurs, g_saver_gone). With a short keep (DM_VK_RAM_SAVER_KEEP_FRAMES 60-90) the saver evicted textures the scene reads every few
// seconds, and each came back with fresh memory and a new upload: Ocarina of Time's route (Strong, 2026-12-09) made 6,168 large images again, 70 GB, and frames of 100 ms or more
// went from 80 to 267. The cost is about 0.3 ms per MB (memory 0.18, upload 0.1) wherever the memory comes from, so the only fix is not evicting what comes back.
// A saver-only eviction notes its texture (storage, size, format) with the frame; an image made for a noted texture within VKTL_SHIELD_WINDOW frames recurs: the saver
// takes it only after VKTL_SHIELD_WINDOW frames unused, not after its keep window. A fixed 3,600-frame shield instead let the saver evict it again once the shield ran out,
// and it came back again: the same route made 9,547 images again (10.4 GB) with the shield (aw392, Strong, keep 60). The ordinary limit and pressure still take it.
// ponytail: a lossy direct-mapped table (a collision drops the older note: that texture is evicted once more before it recurs); a keyed map if that ever shows in the counts
typedef struct { uint64_t key, frame; } vktl_gone;
static inline uint64_t vktl_gone_key(const void *mem, uint32_t w, uint32_t h, uint32_t format) {
    uint64_t k = (uint64_t)(uintptr_t)mem * 0x9E3779B97F4A7C15ull ^ ((uint64_t)w << 32 | h) * 0xC2B2AE3D27D4EB4Full ^ (uint64_t)format * 0x165667B19E3779F9ull;
    return k ? k : 1;   // (0 marks an empty slot)
}
static inline vktl_gone *vktl_gone_slot(vktl_gone *t, uint64_t key) { return &t[(key * 0x9E3779B97F4A7C15ull) >> (64 - VKTL_GONE_BITS)]; }
static inline void vktl_gone_note(vktl_gone *t, uint64_t key, uint64_t frame) { vktl_gone *e = vktl_gone_slot(t, key); e->key = key; e->frame = frame; }
// 1: key was evicted by the saver at most window frames before frame (the note is used up either way)
static inline int vktl_gone_take(vktl_gone *t, uint64_t key, uint64_t frame, uint64_t window) {
    vktl_gone *e = vktl_gone_slot(t, key);
    if (e->key != key) return 0;
    e->key = 0;
    return frame >= e->frame && frame - e->frame <= window;
}

typedef struct { int pressed; } vktl_psi;   // carried between limit updates: the hysteresis' state
// Enter pressure at hold; leave it under ease, and only with some RAM actually free again (the reserve in force plus 256 MiB), so a cache that gave RAM back is not eased
// into a system that has none. The band between the two marks is what damps the cycle: some avg10 is a 10 s average, so leaving it takes tens of seconds and the cache's own
// regrowth has that long to prove it is harmless. psi < 0 (not known) holds the state it had
static inline int vktl_psi_update(vktl_psi *s, const vktl_cfg *c, double psi, uint64_t mem_total, uint64_t mem_avail) {
    if (!c->psi) { s->pressed = 0; return 0; }
    if (psi < 0) return s->pressed;
    if (!s->pressed) { if (psi >= c->hold) s->pressed = 1; return s->pressed; }
    if (psi < c->ease && mem_avail >= vktl_reserve(mem_total, c, 0) + 256 * VKTL_MIB) s->pressed = 0;
    return s->pressed;
}
// The pressure term: past the shrink mark the cache gives back an eighth of what is not the working set at each update, so the images the scene is using (and would upload
// again at once) always stay. Growth needs no term of its own: entering pressure is what raises the reserve, which is the RAM rule's own cap on growth (vktl_reserve).
// Never under the floor
static inline uint64_t vktl_pressure_limit(uint64_t lim, const vktl_in *in, const vktl_cfg *c, int pressed) {
    if (!pressed || in->psi_some10 < c->shrink || in->img_bytes <= in->ws_bytes) return lim;
    uint64_t l = in->img_bytes - (in->img_bytes - in->ws_bytes) / VKTL_PSI_STEP;
    if (l < lim) lim = l;
    return lim < VKTL_FLOOR ? VKTL_FLOOR : lim;
}
// The RAM saver's process budget: DM_VK_RAM_BUDGET_MB (live) when set, else VKTL_SAVER_PCT of MemTotal (mem_total, bytes): about 8 GB on a 12 GB phone (MemTotal ~11.2 GiB),
// about 5 GB on an 8 GB phone (~7.3 GiB). 0 with the saver off or MemTotal not known
// Strong (saver 2), 63 %: on the AYN Thor held to 8 GB (2026-12-11) 70 % left the file cache 100-200 MB in Castle Town and Android closed the game there in one run
// of three; 63 % (4,800 MiB) ran the route with half the frames of 100 ms or more (8.4 a minute against 17), 25.2 fps against 25.4
enum { VKTL_SAVER_PCT = 70, VKTL_SAVER_PCT_STRONG = 63 };
static inline uint64_t vktl_saver_budget(const vktl_cfg *c, int mb, uint64_t mem_total) {
    if (c->saver <= 0) return 0;
    return mb > 0 ? (uint64_t)mb * VKTL_MIB : mem_total / 100 * (c->saver >= 2 ? VKTL_SAVER_PCT_STRONG : VKTL_SAVER_PCT);
}
// The bytes the shipped policy keeps: the floor or the working set, whichever is larger
static inline uint64_t vktl_keep_bytes(uint64_t ws_bytes) { return ws_bytes > VKTL_FLOOR ? ws_bytes : VKTL_FLOOR; }
// KGSL can fail a sample when mapped exceeds total. Keep the last successful sample, including a valid zero.
typedef struct { uint64_t bytes; int known; } vktl_kgsl;
static inline int vktl_kgsl_update(vktl_kgsl *s, int ok, uint64_t bytes) {
    if (ok) { s->bytes = bytes; s->known = 1; }
    return s->known;
}
static inline uint64_t vktl_saver_total(uint64_t cpu_bytes, uint64_t gpu_bytes, int gpu_known, uint64_t cache_allocated) {
    return cpu_bytes + (gpu_known ? gpu_bytes : cache_allocated);
}
// The placed pools count toward the total (DM_VK_RAM_BUDGET_PLACED, live, 1; 0: as before 2026-12-11): the game's memory given to the GPU is pages of a kind neither
// /proc/self/status nor KGSL's mapped and unmapped counters hold (1.4-2.2 GiB in Ocarina of Time), so a budget without them never bound
static inline uint64_t vktl_saver_total_placed(uint64_t total, uint64_t placed, int on) { return on ? total + placed : total; }
static inline uint64_t vktl_saver_keep(const vktl_in *in) {
    return vktl_keep_bytes(in->recent_bytes > in->ws_bytes ? in->recent_bytes : in->ws_bytes);
}
// RAM saver's ceiling on allocated cache memory, including the recent-set floor.
static inline uint64_t vktl_saver_cap(const vktl_in *in) {
    if (!in->saver_budget) return 0;
    uint64_t cap = vktl_sub(in->saver_budget, vktl_sub(in->process_total, in->cache_allocated));
    uint64_t floor = vktl_saver_keep(in);
    return cap > floor ? cap : floor;
}
static inline uint64_t vktl_saver_live_limit(uint64_t cap, uint64_t slack, uint64_t keep) {
    if (!cap) return 0;   // no budget: no cap (vktl_saver_limit leaves the limit), not the keep set
    uint64_t live = vktl_sub(cap, slack);
    return live > keep ? live : keep;
}
static inline uint64_t vktl_saver_limit(uint64_t limit, uint64_t cap) { return cap && cap < limit ? cap : limit; }
// The limit in bytes; floor when nothing is known. MemAvailable under the reserve with DM_VK_IMG_DEFICIT=1 (live, default 0 = off): half the shortfall comes off the cache's own bytes at each update, so
// the images outside the working set give it back (the prune never goes under the working set, vktl_target). Without it the limit stayed at the cache's own size while
// MemAvailable sat ~660 MiB under the reserve with ~800 MiB of the cache outside the working set, and the pressure term only holds until its shrink mark (Ocarina of Time,
// Odin 2, 11 GiB: lmkd killed the game at 14-15 min in two runs). DM_VK_IMG_DEFICIT=0 (the default without counted file-backed pools, vktl_fb_counted), or DM_VK_IMG_PSI=0:
// the shortfall is not counted, as before. Counted file-backed pools come off MemAvailable here (1, not 0, when they are more: known and short)
static inline uint64_t vktl_limit(const vktl_in *in, const vktl_cfg *c, int pressed) {
    uint64_t lim = UINT64_MAX;
    int fbc = vktl_fb_counted(in, c), deficit = c->deficit > 0 || (c->deficit < 0 && fbc);
    uint64_t avail = fbc && in->mem_avail ? (in->mem_avail > in->fb_bytes ? in->mem_avail - in->fb_bytes : 1) : in->mem_avail;
    if (in->mem_total && avail) { uint64_t r = vktl_reserve(in->mem_total, c, pressed);
        uint64_t l = avail >= r ? in->img_bytes + (avail - r) : in->img_bytes;
        if (avail < r && deficit && c->psi) {   // (DM_VK_IMG_PSI=0 stays the build before the pressure rule)
            // Half the shortfall at each update (every 15 frames under pressure, 60 otherwise), not all of it at once: pages the prune frees show in MemAvailable only
            // later, so the whole shortfall would be taken off again before the first eviction counts. Never under the working set (or the floor): a limit under it
            // would make every texture miss start a prune that the working set's guard refuses (vktl_prune_due, vktl_guard_ws)
            uint64_t k = vktl_keep_set(in, c); if (k < VKTL_FLOOR) k = VKTL_FLOOR;
            l = vktl_sub(in->img_bytes, (r - avail) / 2);
            if (l < k) l = k > in->img_bytes ? in->img_bytes : k;
        }
        if (l < lim) lim = l; }
    if (in->heap_budget) {   // the budget is the process's whole share of the heap: what else uses it (guest RAM, buffers, other images) is not the cache's
        uint64_t other = vktl_sub(in->heap_usage, in->img_bytes);
        uint64_t l = vktl_sub(in->heap_budget - in->heap_budget / 16, other); if (l < lim) lim = l;
    } else if (in->heap_size) { uint64_t l = in->heap_size / 2; if (l < lim) lim = l; }   // (no budget: half the heap, which on a unified-memory phone is the RAM)
    if (lim == UINT64_MAX || lim < VKTL_FLOOR) lim = VKTL_FLOOR;
    if (c->psi) lim = vktl_pressure_limit(lim, in, c, pressed);
    return lim;
}
// Prune down to this once over the limit. Under pressure no margin: the 16th exists so one new image does not start another prune, but while the cache holds at what
// it has, a 16th of it (a 2 GiB cache: 128 MiB) pruned at every new image is the thrash the hold was meant to avoid. Never under the working set.
// Both belong to the shipped policy (psi == 1) alone: with the pressure term off, the cache prunes with the margin the build before this rule had
static inline uint64_t vktl_target(uint64_t limit, uint64_t ws_bytes, const vktl_cfg *c, int pressed) {
    uint64_t t = c->psi == 1 && pressed ? limit : limit - limit / 16;
    return ws_bytes > t ? ws_bytes : t;
}
// Whether the working set is protected at all: by the shipped policy, and not under DM_VK_IMG_LIMIT_MB, which replaces the rule and this guard with the pinned limit
static inline int vktl_ws_active(const vktl_cfg *c, int pinned) { return c->psi == 1 && !pinned; }
// Whether this image is the working set (`cur_frame - last_frame` within VKTL_WS_FRAMES: evicting one of those makes the next frames upload it again, which is the churn
// the policy exists to prevent)
static inline int vktl_keep_ws(uint64_t cur_frame, uint64_t last_frame) {
    return last_frame && cur_frame >= last_frame && cur_frame - last_frame <= (uint64_t)VKTL_WS_FRAMES;
}
// Whether the prune may not take this image out of the working set's exclusion and the guard (the two halves of the same rule, for the prune loop and for the test's)
static inline int vktl_skip_ws(const vktl_cfg *c, int pinned, uint64_t cur_frame, uint64_t last_frame) {
    return vktl_ws_active(c, pinned) && vktl_keep_ws(cur_frame, last_frame);
}
// Whether taking evict_bytes out would leave less than what the policy keeps (an eviction is whole images, so one can cross the working set or the floor)
static inline int vktl_guard_ws(const vktl_cfg *c, int pinned, uint64_t total_bytes, uint64_t evict_bytes, uint64_t ws_bytes) {
    return vktl_ws_active(c, pinned) && vktl_sub(total_bytes, evict_bytes) < vktl_keep_bytes(ws_bytes);
}
// A prune spread over frames (DM_VK_PRUNE_MS: a budget of replay-thread time a frame gives to evictions). A miss prunes when the cache is over its limit, or when the
// last prune ran out of its frame's budget (more) before the cache was down to its target (vktl_target's value, given by the caller)
static inline int vktl_prune_due(uint64_t total, uint64_t limit, uint64_t target, int more) { return limit && (total > limit || (more && total > target)); }
static inline int vktl_saver_prune_due(uint64_t total, uint64_t limit, uint64_t target, int more, uint64_t dry_bytes) {
    return total > dry_bytes && vktl_prune_due(total, limit, target, more);
}
// Whether the eviction loop stops before candidate k: the frame's budget (0: none) spent, counting this prune's time; the clock is read every 8 evictions, and the first
// is always made so that a prune moves on even with a budget smaller than one eviction
static inline int vktl_budget_spent(uint64_t budget_ns, int k, uint64_t spent_ns) { return budget_ns && k && !(k & 7) && spent_ns >= budget_ns; }

// Whether an image may be evicted now: not held from outside the recording thread, not a playing video's, its last submission done, unused for VKTL_KEEP_FRAMES frames.
// An image whose content is the GPU's (gpu_owned: rendered, copied or computed into) normally stays: its storage holds what the CPU last wrote, not what the GPU made,
// so a texture made again for it starts empty and stays wrong until the game renders it again (a shadow or a menu background drawn once; docs/reference/rendering.md
// "A GPU-written image evicted and made again empty"). It may go only with allow_gpu (vktl_gpu_gate under pressure or vktl_load_gpu at a loading screen) and after
// VKTL_GPU_FRAMES unused frames. last_frame 0 = never used (kept: it was just made)
static inline int vktl_evictable(uint64_t cur_frame, uint64_t last_frame, int holds, int gpu_owned, int video_playing, int fence_pending, int allow_gpu) {
    if (holds || video_playing || fence_pending || !last_frame || cur_frame <= last_frame) return 0;
    if (gpu_owned) return allow_gpu && cur_frame - last_frame >= (uint64_t)VKTL_GPU_FRAMES;
    return cur_frame - last_frame >= (uint64_t)VKTL_KEEP_FRAMES;
}
// Whether a GPU-written image's content is made again by the game before it reads it: a target drawn in the frames that read it (the scene, a shadow map, a target redrawn
// each frame), written in two frames close together and read no later than its last write. Only such an image may be evicted under pressure. One drawn once, or read in later
// frames than its last write, has its content nowhere else (on the console in its storage), so made again it reads its storage's zeros until the game draws it again: Ocarina of
// Time draws a 260x260 map of Kokiri Forest's floor once per area load and samples it every frame; evicted while the floor was out of view, the floor came back plaid
// (2026-12-07). wr_frame, wr_prev: the frames of its last two GPU writes (vka_img_written); keep: VKTL_KEEP_FRAMES
static inline int vktl_gpu_redrawn(uint64_t last_frame, uint64_t wr_frame, uint64_t wr_prev, uint64_t keep) {
    return wr_prev && wr_frame >= wr_prev && wr_frame - wr_prev <= keep && last_frame <= wr_frame + keep;
}
// Whether image a (storage [a, a + an), last used in frame a_last) was overwritten by the GPU since: image b, written in a later frame, has all of a's storage in its own, or,
// for an a of one level and one layer (one2d), an eighth of it or more. Nothing of such an a is an image of its own, so b over part of it means the game gave a's memory away: in
// Ocarina of Time's Castle Town one target's size follows the camera, every target laid out after it moves in memory each frame, and 800 left ones were kept in 2 seconds, 440 MiB
// (2026-12-11). An eighth, not a byte: a size rounded up must not count as overlap. An a of several levels or layers may have b as one of them, and stays
static inline int vktl_overwritten(uintptr_t a, uint64_t an, uint64_t a_last, int one2d, uintptr_t b, uint64_t bn, uint64_t b_wr) {
    if (!an || b_wr <= a_last) return 0;
    uint64_t lo = a > b ? a : b, hi = a + an < b + bn ? a + an : b + bn;
    return hi > lo && (hi - lo == an || (one2d && hi - lo >= an / 8));
}
// DM_VK_SUP_DIAG: b's overlap with a, and the union so far. In guest address order (img_by_mem) only bytes past the rightmost end can be new.
typedef struct { uint64_t end, bytes; } vktl_cover;
static inline uint64_t vktl_cover_add(vktl_cover *c, uintptr_t a, uint64_t an, uintptr_t b, uint64_t bn) {
    uint64_t lo = a > b ? a : b, hi = a + an < b + bn ? a + an : b + bn;
    if (hi <= lo) return 0;
    if (hi > c->end) { c->bytes += hi - (lo > c->end ? lo : c->end); c->end = hi; }
    return hi - lo;
}
// Whether a parked GPU-written image is kept past DM_VK_IMG_PARK frames (vka_tex.c park_drawn_once): one the game read more than keep frames after its last write, content it
// went on using long after drawing it, like Ocarina of Time's floor maps (drawn at the area load, read for minutes). Its content is nowhere else. A target drawn and read in the
// same frames (drawn every frame, or once for a pass) goes after DM_VK_IMG_PARK frames as before: the game draws it again before it reads it, and keeping it only holds memory
// (2026-12-08: up to 256 of them, 127 MiB, on a field walk when every image not drawn again was kept)
static inline int vktl_park_keep(uint64_t last_frame, uint64_t wr_frame, uint64_t keep) { return wr_frame && last_frame > wr_frame + keep; }
// Whether a parked GPU-written image not read after its last write (vktl_park_keep) is kept all the same: drawn in at most VKTL_KEEP_FRAMES frames in a row (wr_run), at most
// VKTL_PARK_ONCE_MAX bytes, and the bytes already kept so (kept) plus its own within cap. Ocarina of Time paints the maps of its far terrain tiles at an area load (a paint and a
// mip pass, one or two frames) and lets their texture objects go at once; a new texture object over the same storage draws the floor later without painting it again (on the
// console the storage holds the paint). The map expired after DM_VK_IMG_PARK frames and came back from its zero storage: the road at Lon Lon Ranch streaky (2026-12-12).
// A target drawn every frame (wr_run past VKTL_KEEP_FRAMES) or a large one still goes after DM_VK_IMG_PARK frames; cap 0 = none kept so (DM_VK_IMG_PARK_ONCE_MB)
enum { VKTL_PARK_ONCE_MAX = 1 << 20 };
static inline int vktl_park_once_mb(int saver, int mb) { return mb <= 0 ? 0 : saver >= 2 && mb > 4 ? 4 : mb; }
// Only the extra keeps can go to meet Strong's budget, and only while the device is short of memory.
static inline int vktl_park_once_pressure(int saver, int tight, int saver_due) { return saver >= 2 && tight && saver_due; }
static inline int vktl_park_keep_once(uint64_t wr_frame, uint32_t wr_run, uint64_t bytes, uint64_t kept, uint64_t cap) {
    return wr_frame && wr_run && wr_run <= VKTL_KEEP_FRAMES && bytes && bytes <= VKTL_PARK_ONCE_MAX && bytes <= cap && kept <= cap - bytes;
}
// Whether a parked image goes now (vka_tex.c park_expire): after park_frames frames, or at once when parking is off. A kept one (vktl_park_keep) stays until its storage is
// reused by another image or its pool goes: Ocarina of Time makes new texture objects
// over its floor maps when Link moves between rooms of a dungeon and does not draw them again (on the console their storage still holds them), and a map whose image had
// gone after 30 frames came back from its zero storage, the floor plaid (2026-12-08)
static inline int vktl_park_expired(uint64_t cur, uint64_t parked, int park_frames, int keep) { return !park_frames || (!keep && cur - parked >= (uint64_t)park_frames); }
// Whether two storage ranges share a byte (a parked image drawn once goes when a new image is made over any of its storage)
static inline int vktl_ranges_overlap(uintptr_t a, uint64_t an, uintptr_t b, uint64_t bn) { return an && bn && a < b + bn && b < a + an; }
static inline int vktl_pack_visits(uint32_t *left, uint32_t sampled, uint32_t storage) {
    uint64_t visits = 2 * ((uint64_t)sampled + storage);
    if (visits > *left) return 0;
    *left -= (uint32_t)visits;
    return 1;
}

// A refused block can spend the entire slot budget. After a miss, advance one rank so every
// block gets a fresh budget in a stable list. A successful reservation restarts at the emptiest.
typedef struct { int first, end; } vktl_drain_span;
static inline vktl_drain_span vktl_drain_scan(int idle, int n, int *next) {
    int first = idle && *next < n ? *next : 0;
    *next = idle && first + 1 < n ? first + 1 : 0;
    return (vktl_drain_span){first, idle && n - first > 4 ? first + 4 : n};
}

// A normal drain below the slack limit would have done nothing. With Strong, move one sparse block into existing holes.
// The prepare must already have passed the contiguous done-fence check. A timed-out pass has no move budget.
static inline int vktl_idle_pack(int saver, uint64_t slack, int move_mb, int incomplete, uint64_t fence, uint64_t highest) {
    return saver >= 2 && slack >= 64 * VKTL_MIB && move_mb > 0 && !incomplete && fence && fence == highest;
}

// The pressure gate (independent of vktl_load_gpu): the pressure policy pressed past its shrink mark, or MemAvailable under gpu_avail
// (DM_VK_IMG_GPU_AVAIL_MB, 0 = off). On a 12 GB phone lmkd ends the foreground game with MemAvailable near 650 MiB while PSI some avg10 stays far under the shrink mark
// (Ocarina of Time on an Odin 2: 3.3 % at one kill; the one 26.9 % reading of another run gave back 747 MiB at once), so the shrink mark alone may never open it.
// mem_avail 0 = not known: only the shrink mark
static inline int vktl_gpu_gate(const vktl_cfg *c, int pressed, double psi_some10, uint64_t mem_avail, uint64_t gpu_avail) {
    if (c->psi == 1 && pressed && psi_some10 >= c->shrink) return 1;
    return gpu_avail && mem_avail && mem_avail < gpu_avail;
}
// A loading screen (RAM saver, DM_VK_IMG_LOAD_DROP): what is drawn falls to under a quarter of the cache's bytes, and VKTL_LOAD_BYTES of images are made while it stays there (a
// menu over the game draws as little but makes next to none). The last area's images then go at once instead of after DM_VK_IMG_KEEP_FRAMES frames with a little off the
// limit at each update: that is 5 s and more of a load, in which the next area's images come on top, and every kill of Ocarina of Time on a 12 GB device was on a loading
// screen, 11-13 s in, with 1.4-2 GB of images against 60 MB drawn (2026-12-10). Kept: what was used since the fall (frame), which is the next area's
typedef struct { uint64_t frame, made; int on; } vktl_load;   // frame: where the fall was seen (0: none now); made: the bytes of images made until then
#define VKTL_LOAD_BYTES (256 * VKTL_MIB)
#define VKTL_LOAD_TAIL_NS 3000000000ull
static inline int vktl_load_stage(int saver, int enabled, uint64_t until, uint64_t now) {
    return saver >= 2 && enabled && until > now;
}
static inline int vktl_load_update(vktl_load *s, int use, uint64_t cur_frame, uint64_t img_bytes, uint64_t ws_bytes, uint64_t made) {
    if (!use || ws_bytes >= img_bytes / 4) { s->frame = s->made = 0; return s->on = 0; }
    if (!s->frame) { s->frame = cur_frame; s->made = made; }
    return s->on = made - s->made >= VKTL_LOAD_BYTES;
}
// The frames the cache's images are kept for meanwhile: those since the fall
static inline int vktl_load_keep_frames(const vktl_load *s, uint64_t cur_frame, int frames) {
    uint64_t since = cur_frame - s->frame + VKTL_WS_FRAMES;
    return s->on && since < (uint64_t)frames ? (int)since : frames;
}
// Whether a GPU-written image may go then too (beside vktl_gpu_redrawn and VKTL_GPU_FRAMES): one the game drew in this many frames in a row, a target of its every frame (Ocarina of
// Time's 299 MiB shadow map), so never a map drawn over the first few frames of an area
enum { VKTL_GPU_RUN = 16 };
// A read before this frame's first write can use the previous frame's content, even once in a long run of redraws. wr_frame includes binds. first is the fence of
// the first recorded write in wr_frame, zero for a bind alone. Pool feedback arrives later: if the order inside a submission is unknown, keep the image.
static inline int vktl_gpu_history(uint64_t read_frame, uint64_t wr_frame, uint64_t first, uint64_t read_fence) {
    return read_frame != wr_frame || !first || (read_fence && read_fence <= first);
}
static inline int vktl_load_gpu(const vktl_load *s, uint32_t wr_run, int mode, int history) {
    return s->on && wr_run >= VKTL_GPU_RUN && (mode == 2 || (mode == 1 && !history));
}
// Eviction order: Strong's extra keeps under pressure, uploadable images, other GPU-only images. Oldest first within each class.
enum { VKTL_ONCE_FIRST = -1 };
static inline int vktl_order(int gpu_a, uint64_t last_a, int gpu_b, uint64_t last_b) {
    if (gpu_a != gpu_b) return gpu_a - gpu_b;
    return last_a < last_b ? -1 : last_a > last_b;
}

// /proc/pressure/memory's text into a percentage: the avg10 of the line that starts with key, or -1 when the buffer, the line or a figure the kernel does not give is not
// there. Free of stdio so the host test reads the real file's shape (and a kernel that gives only one line) as well as vka_tex.c does
static inline double vktl_psi_field(const char *b, const char *key) {
    if (!b) return -1;
    size_t k = 0; while (key[k]) k++;
    for (const char *s = b; (s = strstr(s, key)); s += k) {
        if (s != b && s[-1] != '\n') continue;   // ("notfull avg10=" is not "full avg10=")
        if (s[k] < '0' || s[k] > '9') continue;  // (the field's number starts here: strtod would skip a newline and borrow the next line's)
        char *end; double v = strtod(s + k, &end);
        if (end == s + k) continue;              // (no number at all: not known, not 0)
        if (*end && *end != ' ' && *end != '\n' && *end != '\r') continue;
        if (!(v >= 0.0) || v > 100.0) continue;  // (a NaN, an infinity or a figure no percentage reaches)
        return v;
    }
    return -1;
}
#define VKTL_PSI_SOME "some avg10="
#define VKTL_PSI_FULL "full avg10="
#endif
