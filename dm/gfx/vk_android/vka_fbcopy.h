// File-backed pools (vka_mem.c). One bit a guest page for the game's memcpy counters: a small copy can check both ends without taking the pieces' lock.
// Only the counters use it. The decision to make pages unwritten still uses the piece under the lock.
#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <stddef.h>

enum { VKFB_PG = 4096, VKFB_FRESH_RUN = 4 };
typedef struct { uintptr_t lo, hi; _Atomic uint64_t *bits; } vkfb_pages;
static inline uint64_t vkfb_mask(size_t first, size_t last) {   // inclusive, in one word
    return (UINT64_MAX << (first & 63)) & (UINT64_MAX >> (63 - (last & 63)));
}
static inline void vkfb_mark(vkfb_pages *p, uintptr_t lo, uintptr_t hi, int set) {   // whole pages, writers under g_fbmu
    if (lo < p->lo) lo = p->lo;
    if (hi > p->hi) hi = p->hi;
    if (hi <= lo) return;
    size_t a = (lo - p->lo) / VKFB_PG, b = (hi - 1 - p->lo) / VKFB_PG;
    while (a <= b) {
        size_t last = (a | 63) < b ? (a | 63) : b;
        uint64_t mask = vkfb_mask(a, last), w = atomic_load_explicit(&p->bits[a / 64], memory_order_relaxed);
        atomic_store_explicit(&p->bits[a / 64], set ? w | mask : w & ~mask, memory_order_relaxed);
        a = last + 1;
    }
}
static inline size_t vkfb_covered(const vkfb_pages *p, uintptr_t lo, size_t n) {   // bytes in file-backed pages, including partial ends
    uintptr_t hi = lo + n;
    if (lo < p->lo) lo = p->lo;
    if (hi > p->hi) hi = p->hi;
    if (hi <= lo) return 0;
    size_t first = (lo - p->lo) / VKFB_PG, b = (hi - 1 - p->lo) / VKFB_PG, bytes = 0;
    if (first == b) return (atomic_load_explicit(&p->bits[first / 64], memory_order_relaxed) >> (first & 63) & 1) ? hi - lo : 0;
    for (size_t a = first; a <= b;) {
        size_t last = (a | 63) < b ? (a | 63) : b;
        uint64_t w = atomic_load_explicit(&p->bits[a / 64], memory_order_relaxed) & vkfb_mask(a, last);
        if (w) {
            bytes += (size_t)__builtin_popcountll(w) * VKFB_PG;
            if (a == first && (w >> (a & 63) & 1)) bytes -= lo % VKFB_PG;
            if (last == b && (w >> (b & 63) & 1)) bytes -= -hi % VKFB_PG;
        }
        a = last + 1;
    }
    return bytes;
}
// The run the destination mincore found. Count only the missing bytes left alone for being under the threshold.
static inline int vkfb_short_run(size_t pages, size_t *skipped) {
    if (pages >= VKFB_FRESH_RUN) return 0;
    *skipped += pages * VKFB_PG;
    return 1;
}
