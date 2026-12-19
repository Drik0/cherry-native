// What a render condition on two counter records does at record time (vka_exec.c OP_RENDER_COND, "Render conditions on the GPU"): decided on the CPU, handed to the GPU as
// a conditional-rendering predicate (VK_EXT_conditional_rendering over the occlusion query's own result), or unknown (drawn: today's rule, right for occlusion culling)
#ifndef VKA_RCGPU_H
#define VKA_RCGPU_H
#include <stdint.h>
enum { RCG_CPU_DRAW, RCG_CPU_SKIP, RCG_UNKNOWN, RCG_GPU, RCG_N };
// Why a condition stayed unknown (the statistics line names them in this order)
enum { RCGF_OFF,      // DM_VK_RC_GPU=0
       RCGF_NOFEAT,   // no conditionalRendering on the device, no occlusion queries counted, or no predicate buffer
       RCGF_CONST,    // a record the replay writes as a constant, or not readable
       RCGF_BOTH,     // both records still in flight
       RCGF_CHAIN,    // the in-flight count goes on from an earlier report (no reset before its segment)
       RCGF_COUNT,    // compared with a count other than its segment's draws counted 1 (not a zero / nonzero test)
       RCGF_SPLIT,    // its segment is several Vulkan queries (a pass split between reset and report)
       RCGF_ORDER,    // its result is not copied ahead of the condition (same submission) or its slot was reused
       RCGF_BLOCK,    // the block holds work Vulkan does not predicate here, or runs past what the look-ahead sees
       RCGF_N };
enum { RCG_SAT = 0xFFFF };   // nq and lost as kept per report (saturated)
// One record of the pair: known on the CPU (v), a counted samples-passed report still in flight (pend: its segment is nq queries plus lost draws counted 1 each with no
// query, fresh = a reset came before the segment so the count starts from 0; ok = its result is copied ahead of the condition), or neither (a constant)
typedef struct { int known; uint64_t v; int pend, fresh, ok; uint32_t nq, lost; } rcg_side;
// mode 0 draws if the counts are equal, 1 if not (NVN's RENDER_IF_EQUAL / RENDER_IF_NOT_EQUAL). gpu: 0 = DM_VK_RC_GPU=0 (the old rule: unknown unless both are known),
// 1 = on without a GPU path (no feature or buffer: only what the CPU can decide), 2 = on with it. Returns RCG_*; for RCG_UNKNOWN *why = RCGF_*; for RCG_GPU *which = the
// in-flight side (0 a, 1 b) and *inv = 1 when the block draws only if its query read 0 (the inverted predicate).
// An in-flight count is lost + its queries' samples (+ the count before it when not fresh), so it is never below lost: a known count below it differs whatever the GPU
// finds. A segment with no query holds exactly lost. Otherwise only a comparison that is a zero / nonzero test of one query goes to the GPU
static inline int rcg_decide(uint32_t mode, rcg_side a, rcg_side b, int gpu, int *why, int *which, int *inv) {
    *why = RCGF_N; *which = 0; *inv = 0;
    if (a.known && b.known) return (mode ? a.v == b.v : a.v != b.v) ? RCG_CPU_SKIP : RCG_CPU_DRAW;
    if (!gpu) { *why = RCGF_OFF; return RCG_UNKNOWN; }
    if (a.pend && b.pend) { *why = RCGF_BOTH; return RCG_UNKNOWN; }
    if (!(a.pend && b.known) && !(b.pend && a.known)) { *why = RCGF_CONST; return RCG_UNKNOWN; }
    rcg_side p = a.pend ? a : b; uint64_t k = a.pend ? b.v : a.v;
    if (k < p.lost) return mode ? RCG_CPU_DRAW : RCG_CPU_SKIP;   // the counts differ
    if (!p.fresh) { *why = RCGF_CHAIN; return RCG_UNKNOWN; }
    if (p.lost >= RCG_SAT) { *why = RCGF_COUNT; return RCG_UNKNOWN; }
    if (!p.nq) { int eq = k == p.lost; return (mode ? eq : !eq) ? RCG_CPU_SKIP : RCG_CPU_DRAW; }
    if (k != p.lost) { *why = RCGF_COUNT; return RCG_UNKNOWN; }
    if (p.nq > 1) { *why = RCGF_SPLIT; return RCG_UNKNOWN; }
    if (gpu < 2) { *why = RCGF_NOFEAT; return RCG_UNKNOWN; }
    if (!p.ok) { *why = RCGF_ORDER; return RCG_UNKNOWN; }
    *which = a.pend ? 0 : 1; *inv = mode == 0;   // equal counts = the query read 0
    return RCG_GPU;
}
// min(samples, 1) is exactly the non-inverted predicate for a single draw.
// An inverted comparison or a draw with its own count needs conditional rendering.
static inline int rcg_use_count(int supported, int single, int inverted) {
    return supported && single && !inverted;
}
// A copied query result in the predicate buffer's slot s % n still holds query s at record time while query s + n has not begun (its copy comes after it): head is the
// next query's sequence number, lo..copied the queries whose copies are recorded
static inline int rcg_slot_ok(uint64_t s, uint64_t lo, uint64_t copied, uint64_t head, uint64_t n) { return s >= lo && s < copied && head <= s + n; }
#endif
