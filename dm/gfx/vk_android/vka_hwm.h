// The highest value noted over a recent span (vka_dev.c: staging bytes in use, so idle staging is kept up to what recent frames took): two windows of win, the current
// and the one before, so the peak covers between win and 2 * win of the past and a quiet span lets it fall. Pure; tested in dm/host/tests/t_android_hwm.c
#pragma once
#include <stdint.h>
#include <math.h>

// The upload thresholds follow the load window unless explicitly set (including zero).
enum { VKHW_LOAD_BATCH_MB = 16, VKHW_LOAD_INFLIGHT_MB = 32 };
static inline double vkhw_upload_mb(double configured, int load, double normal, double loading) {
    return isnan(configured) ? (load ? loading : normal) : configured;
}

typedef struct { uint64_t hw[2], t; } vkhw;
static inline uint64_t vkhw_note(vkhw *h, uint64_t now, uint64_t win, uint64_t v) {   // notes v at now; returns the peak of the two windows
    if (now - h->t >= win) { h->hw[1] = now - h->t < 2 * win ? h->hw[0] : 0; h->hw[0] = 0; h->t = now; }
    if (v > h->hw[0]) h->hw[0] = v;
    return h->hw[0] > h->hw[1] ? h->hw[0] : h->hw[1];
}
// Even a short submission owns its whole block until its fence passes. Start small on Strong.
// Only the first block qualifies, and only for a request up to 1 MiB. A stream of large layers (e.g. 2.25 MiB each)
// would waste nearly half of each small block. Growing submissions use the usual prewarmed 16 MiB blocks.
static inline uint64_t vkhw_block_bytes(int saver, int first, uint64_t n) {
    if (saver >= 2 && first && n <= (1u << 20)) return 4u << 20;
    return n <= (16u << 20) ? 16u << 20 : (n + 65535) & ~UINT64_C(65535);
}
// Only for a block whose fence has passed. The pressure cap can shrink the usual allowance, never enlarge it.
static inline int vkhw_keep(uint64_t idle, uint64_t size, uint64_t room, int cap_mb) {
    uint64_t after = idle + size;
    if (cap_mb >= 0 && after > ((uint64_t)cap_mb << 20)) return 0;
    return after <= room || (size <= (16u << 20) && after <= (64u << 20));
}
