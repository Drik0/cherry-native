// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>

// The caller holds the job mutex. Completion alone never makes a buffer usable.
typedef struct { uint32_t seq, us; int done, ok; } F4Slot;

static inline void f4_finish(F4Slot *slot, uint32_t seq, int ok, uint32_t us) {
    if (slot->seq == seq && !slot->done) *slot = (F4Slot){seq, us, 1, ok};
}
static inline int f4_valid(F4Slot slot, uint32_t expected) {
    return slot.done && slot.ok && slot.seq == expected;
}

// In bounded-wait mode only one job may be outstanding. A missed result owns its buffers until it
// finishes, but it is too old to display even if it succeeded.
typedef enum { F4_BUSY, F4_DISCARD, F4_USE, F4_ERROR } F4Result;
static inline F4Result f4_collect(F4Slot slot, uint32_t expected, int *late) {
    if (slot.seq != expected) return F4_ERROR;
    if (!slot.done) {
        *late = 1;
        return F4_BUSY;
    }
    if (!f4_valid(slot, expected)) return F4_ERROR;
    if (!*late) return F4_USE;
    *late = 0;
    return F4_DISCARD;
}

// Staged copies can finish too late for the next frame. Keep the bounded
// wait unless the small graph actually bound a shared tensor buffer.
static inline int f4_can_overlap(int requested, int small, int bound, int staged) {
    return requested && small && bound && !staged;
}

// No-wait mode can queue the other slot while the previous job runs. Never
// recycle an outstanding slot, even after a reset or a skipped submission.
// DISCARD submits a new job while the GPU finishes the saved colour when valid.
static inline F4Result f4_overlap(F4Slot prev, uint32_t expected, F4Slot reuse, int submitted) {
    if (prev.seq != expected || (prev.done && !prev.ok)) return F4_ERROR;
    if (submitted) {
        if (reuse.seq != expected - 1u || (reuse.done && !reuse.ok)) return F4_ERROR;
        if (!reuse.done) return F4_BUSY;
    }
    return prev.done ? F4_USE : F4_DISCARD;
}

// A frame may record two sets of passes (prepass plus previous postpass
// or same-frame GPU completion). Keep each pair until its GPU fence retires.
// NPU completion says nothing about descriptor or uniform lifetime.
enum { F4_PAIRS = 8 };
typedef struct { uint64_t fence[F4_PAIRS]; } F4Pairs;
static inline int f4_reserve_pair(F4Pairs *pairs, uint64_t fence, uint64_t done) {
    if (fence <= done) return -1;
    for (int i = 0; i < F4_PAIRS; ++i) {
        if (pairs->fence[i] > done) continue;
        pairs->fence[i] = fence;
        return 2 * i;
    }
    return -1;
}
