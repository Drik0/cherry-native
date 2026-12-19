// Memory of freed large images kept for the next ones (vka_imgmem.c "Spare image memory"): the list of kept allocations, oldest first. No Vulkan, no locking (the caller's), so
// the host tests run it on the Mac (dm/host/tests/t_android_imgmem.c)
#pragma once
#include <stdint.h>
#include <string.h>

typedef struct { uint64_t mem, size, t; uint32_t type; } vksp_ent;   // mem: the VkDeviceMemory; t: when it was kept (ns)
enum { VKSP_N = 64 };
typedef struct { vksp_ent e[VKSP_N]; int n; uint64_t bytes; } vksp_tab;

static inline vksp_ent vksp_pop(vksp_tab *s, int i) {   // out of the list; mem 0: there is no entry i
    vksp_ent r = {0};
    if (i < 0 || i >= s->n) return r;
    r = s->e[i]; s->n--; s->bytes -= r.size;
    memmove(&s->e[i], &s->e[i + 1], (size_t)(s->n - i) * sizeof *s->e);
    return r;
}
// The smallest kept memory of the type that holds size bytes and is at most an eighth larger (the rest would be lost while the image lives), taken; mem 0: none
static inline vksp_ent vksp_take(vksp_tab *s, uint32_t type, uint64_t size) {
    int at = -1;
    for (int i = 0; i < s->n; i++)
        if (s->e[i].type == type && s->e[i].size >= size && s->e[i].size - size <= size / 8 && (at < 0 || s->e[i].size < s->e[at].size)) at = i;
    return vksp_pop(s, at);
}
static inline int vksp_put(vksp_tab *s, vksp_ent e, uint64_t cap) {   // 1 = kept; 0 = no room under cap bytes: the caller frees the oldest (vksp_pop 0) and asks again, or frees e
    if (s->n == VKSP_N || e.size > cap || s->bytes > cap - e.size) return 0;
    s->e[s->n++] = e; s->bytes += e.size; return 1;
}
static inline vksp_ent vksp_old(vksp_tab *s, uint64_t now, uint64_t age) { return vksp_pop(s, s->n && now - s->e[0].t >= age ? 0 : -1); }   // the oldest, when kept for age or longer

// A smaller shared block releases holes sooner as textures come and go. Use it by default only
// when the driver reports an unrestricted allocation count. Placed pools alone can take 4,000.
#define VKA_IMEM_MAX (4ull << 20)   // dedicated from here on, also the lower limit for small spares
static inline int vksp_block_default(int saver, uint32_t max_count) {
    if (saver >= 2 && max_count == UINT32_MAX) return 4;
    return saver > 0 ? 8 : 64;
}
static inline uint64_t vksp_block_bytes(int mb) {
    return (uint64_t)(mb >= 4 && mb <= 64 && !(mb & (mb - 1)) ? mb : 64) << 20;
}
static inline int vksp_block_fits(uint64_t size, uint64_t alignment, uint64_t block) {
    uint64_t limit = block < VKA_IMEM_MAX ? block : VKA_IMEM_MAX;
    return size < limit && alignment <= limit;
}

// Blocks by content (vka_imgmem.c "Two block lists"): whether a block may take an image of kind want (0 from the game's storage, 1 the GPU's own content; -1: the lists are
// not kept apart). An empty block takes either and becomes that kind's
static inline int vksp_blk_takes(int blk_kind, int blk_empty, int want) { return want < 0 || blk_empty || blk_kind == want; }
// Which list a dedicated allocation of size bytes may be kept in (vka_imgmem.c "Spare image memory"): 1 the large one (from big_min), 0 the small one (from small_min:
// the textures a game streams into the same storage again and again), -1 none
static inline int vksp_class(uint64_t size, uint64_t small_min, uint64_t big_min) { return size >= big_min ? 1 : size >= small_min ? 0 : -1; }
