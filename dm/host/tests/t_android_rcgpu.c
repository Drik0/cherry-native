// What a render condition on two counter records does at record time (dm/gfx/vk_android/vka_rcgpu.h; vka_exec.c "Render conditions on the GPU"): known records decide on the
// CPU; an occlusion report still in flight goes to the GPU only when the comparison is a zero / nonzero test of one query's result, else it stays unknown (drawn).
// Ocarina of Time's culling: "draw if not equal" between last frame's samples-passed report (in flight) and a record no report writes (0)
#include <stdio.h>
#include "../../gfx/vk_android/vka_rcgpu.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static rcg_side known(uint64_t v) { rcg_side s = {1, v, 0, 0, 0, 0, 0}; return s; }
static rcg_side pend(int fresh, uint32_t nq, uint32_t lost, int ok) { rcg_side s = {0, 0, 1, fresh, ok, nq, lost}; return s; }
static rcg_side constant(void) { rcg_side s = {0, 0, 0, 0, 0, 0, 0}; return s; }

int main(void) {
    int why, which, inv;
    CHECK(rcg_use_count(1, 1, 0), "single draw can consume the copied count");
    CHECK(!rcg_use_count(1, 1, 1), "inverted condition needs the global predicate");
    CHECK(!rcg_use_count(1, 0, 0), "keep the original count on a multi-draw");
    CHECK(!rcg_use_count(0, 1, 0), "unavailable or disabled indirect count");
    // Both known: the CPU, both modes (mode 1 = draw if not equal)
    CHECK(rcg_decide(1, known(0), known(0), 2, &why, &which, &inv) == RCG_CPU_SKIP, "equal counts under draw-if-not-equal were not skipped");
    CHECK(rcg_decide(0, known(0), known(0), 2, &why, &which, &inv) == RCG_CPU_DRAW, "equal counts under draw-if-equal were not drawn");
    CHECK(rcg_decide(1, known(5), known(0), 0, &why, &which, &inv) == RCG_CPU_DRAW, "known counts were not decided with the switch off");
    // The game's pattern: one query, nothing counted 1, against 0
    CHECK(rcg_decide(1, pend(1, 1, 0, 1), known(0), 2, &why, &which, &inv) == RCG_GPU && which == 0 && !inv, "draw-if-not-equal against 0 was not a plain predicate on the query");
    CHECK(rcg_decide(0, pend(1, 1, 0, 1), known(0), 2, &why, &which, &inv) == RCG_GPU && inv, "draw-if-equal against 0 was not an inverted predicate (drawn only if the query read 0)");
    CHECK(rcg_decide(1, known(0), pend(1, 1, 0, 1), 2, &why, &which, &inv) == RCG_GPU && which == 1, "the in-flight record second was not the predicate's");
    // Draws counted 1 without a query: equal to them is still a zero test; below them the counts differ whatever the GPU finds
    CHECK(rcg_decide(1, pend(1, 1, 2, 1), known(2), 2, &why, &which, &inv) == RCG_GPU && !inv, "a comparison with the draws counted 1 was not a predicate on the query");
    CHECK(rcg_decide(1, pend(1, 1, 3, 1), known(2), 2, &why, &which, &inv) == RCG_CPU_DRAW, "a known count below the draws counted 1 did not draw under draw-if-not-equal");
    CHECK(rcg_decide(0, pend(0, 4, 3, 0), known(2), 1, &why, &which, &inv) == RCG_CPU_SKIP, "a known count below the draws counted 1 was not skipped under draw-if-equal");
    // No query in the segment: the count is exactly the draws counted 1
    CHECK(rcg_decide(1, pend(1, 0, 0, 0), known(0), 1, &why, &which, &inv) == RCG_CPU_SKIP, "an empty segment against 0 was not skipped under draw-if-not-equal");
    // Fallbacks: today's rule (unknown, drawn) with the reason
    CHECK(rcg_decide(1, pend(1, 1, 0, 1), known(0), 0, &why, &which, &inv) == RCG_UNKNOWN && why == RCGF_OFF, "DM_VK_RC_GPU=0 did not keep the old rule");
    CHECK(rcg_decide(1, pend(1, 1, 0, 1), known(0), 1, &why, &which, &inv) == RCG_UNKNOWN && why == RCGF_NOFEAT, "no GPU path went to the GPU");
    CHECK(rcg_decide(1, pend(1, 1, 0, 1), pend(1, 1, 0, 1), 2, &why, &which, &inv) == RCG_UNKNOWN && why == RCGF_BOTH, "two in-flight records went to the GPU");
    CHECK(rcg_decide(1, constant(), known(0), 2, &why, &which, &inv) == RCG_UNKNOWN && why == RCGF_CONST, "a constant record was decided");
    CHECK(rcg_decide(1, pend(0, 1, 0, 1), known(0), 2, &why, &which, &inv) == RCG_UNKNOWN && why == RCGF_CHAIN, "a count going on from an earlier report went to the GPU");
    CHECK(rcg_decide(1, pend(1, 1, 0, 1), known(7), 2, &why, &which, &inv) == RCG_UNKNOWN && why == RCGF_COUNT, "a comparison with a nonzero count went to the GPU");
    CHECK(rcg_decide(1, pend(1, 2, 0, 1), known(0), 2, &why, &which, &inv) == RCG_UNKNOWN && why == RCGF_SPLIT, "a segment of two queries went to the GPU");
    CHECK(rcg_decide(1, pend(1, 1, 0, 0), known(0), 2, &why, &which, &inv) == RCG_UNKNOWN && why == RCGF_ORDER, "a result not copied ahead went to the GPU");
    CHECK(rcg_decide(1, pend(1, 1, RCG_SAT, 1), known(RCG_SAT), 2, &why, &which, &inv) == RCG_UNKNOWN && why == RCGF_COUNT, "a saturated count of draws counted 1 was compared exactly");
    // The predicate buffer's slot still holds the query while the query a ring later has not begun
    CHECK(rcg_slot_ok(10, 0, 20, 100, 16384), "a copied slot was not usable");
    CHECK(!rcg_slot_ok(20, 0, 20, 100, 16384), "a slot whose copy is not recorded was usable");
    CHECK(!rcg_slot_ok(5, 6, 20, 100, 16384), "a slot from before the copies began was usable");
    CHECK(!rcg_slot_ok(10, 0, 20, 10 + 16384 + 1, 16384), "a slot the ring reused was usable");
    printf("%s: %s\n", __FILE__, fails ? "FAILED" : "ok");
    return fails != 0;
}
