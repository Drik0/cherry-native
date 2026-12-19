// The resident keeper's walk (dm/gfx/vk_android/vka_reskeep.h; vka_mem.c "Resident keeper", DM_MEM_KEEP): residency vectors as mincore gives them, the runs of
// missing pages, the budget that cuts a pass short and the cursor that resumes there, and regions that go away between passes
#include "../../gfx/vk_android/vka_reskeep.h"
#include "../../gfx/vk_android/vka_fbcopy.h"
#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define PG ((uintptr_t)VKRK_PG)

static void fill(unsigned char *v, size_t n, const char *s) { for (size_t i = 0; i < n; i++) v[i] = s[i] == '.' ? 0 : 1; }   // '.' missing, anything else resident

static void test_all_resident(void) {
    unsigned char v[16]; fill(v, 16, "################");
    vkrk_run r[8]; int n = -1; uintptr_t stop = 0;
    size_t b = vkrk_runs(v, 16, 0x100000, 64 * PG, r, 8, &n, &stop);
    CHECK(b == 0 && n == 0 && stop == 0x100000 + 16 * PG, "all resident: %zu bytes in %d runs, stop %#lx", b, n, (unsigned long)stop);
    v[3] = 0x81; v[4] = 0x01;   // (mincore's other bits mean nothing)
    b = vkrk_runs(v, 16, 0x100000, 64 * PG, r, 8, &n, &stop); CHECK(b == 0 && n == 0, "bits above bit 0 read as missing");
}

static void test_run_in_middle(void) {
    unsigned char v[16]; fill(v, 16, "#####....#######");
    vkrk_run r[8]; int n; uintptr_t stop;
    size_t b = vkrk_runs(v, 16, 0x100000, 64 * PG, r, 8, &n, &stop);
    CHECK(n == 1 && r[0].lo == 0x100000 + 5 * PG && r[0].hi == 0x100000 + 9 * PG && b == 4 * PG && stop == 0x100000 + 16 * PG,
          "one run: %d runs, [%#lx, %#lx), %zu bytes", n, (unsigned long)r[0].lo, (unsigned long)r[0].hi, b);
    fill(v, 16, "..##.#.#######..");
    b = vkrk_runs(v, 16, 0, 64 * PG, r, 8, &n, &stop);
    CHECK(n == 4 && b == 6 * PG && r[0].lo == 0 && r[0].hi == 2 * PG && r[1].lo == 4 * PG && r[1].hi == 5 * PG && r[3].lo == 14 * PG && r[3].hi == 16 * PG,
          "four runs at the edges and between: %d runs, %zu bytes", n, b);
    size_t c = vkrk_runs(v, 16, 0, 0, NULL, 0, &n, &stop);   // counted only: no budget, no limit
    CHECK(c == 6 * PG && n == 4 && stop == 16 * PG, "counted only: %zu bytes, %d runs", c, n);
}

// A run across a window border is two runs, one in each window, and nothing is lost or counted twice
static void test_window_borders(void) {
    vkrk_reg reg = {0x200000, 0x200000 + 12 * PG};
    unsigned char v[12]; fill(v, 12, "##......##..");   // window 1: pages 0-3, window 2: 4-7, window 3: 8-11
    uintptr_t cur = 0, lo, hi; size_t total = 0; int runs = 0;
    for (int w = 0; w < 3; w++) {
        int i = vkrk_window(&reg, 1, cur, 4 * PG, &lo, &hi);
        CHECK(i == 0 && lo == reg.lo + (uintptr_t)w * 4 * PG && hi == lo + 4 * PG, "window %d: [%#lx, %#lx)", w, (unsigned long)lo, (unsigned long)hi);
        vkrk_run r[4]; int n; uintptr_t stop;
        total += vkrk_runs(v + (lo - reg.lo) / PG, (hi - lo) / PG, lo, 64 * PG, r, 4, &n, &stop); runs += n;
        if (w == 0) CHECK(n == 1 && r[0].lo == reg.lo + 2 * PG && r[0].hi == reg.lo + 4 * PG, "window 1 ends in a run: [%#lx, %#lx)", (unsigned long)r[0].lo, (unsigned long)r[0].hi);
        if (w == 1) CHECK(n == 1 && r[0].lo == reg.lo + 4 * PG && r[0].hi == reg.lo + 8 * PG, "window 2 is one run");
        CHECK(stop == hi, "window %d taken whole", w);
        cur = stop;
    }
    CHECK(total == 8 * PG && runs == 3, "across the borders: %zu bytes in %d runs", total, runs);
    int i = vkrk_window(&reg, 1, cur, 4 * PG, &lo, &hi);   // past the region's end: wraps to its start
    CHECK(i == 0 && lo == reg.lo, "wraps at the end: %#lx", (unsigned long)lo);
    i = vkrk_window(&reg, 1, reg.lo + 10 * PG, 4 * PG, &lo, &hi);
    CHECK(i == 0 && lo == reg.lo + 10 * PG && hi == reg.hi, "the last window stops at the region's end: [%#lx, %#lx)", (unsigned long)lo, (unsigned long)hi);
}

// The budget cuts a run, the pass stops there, and the next pass resumes at the first page not taken
static void test_budget(void) {
    unsigned char v[16]; fill(v, 16, "##......##....##");
    vkrk_run r[8]; int n; uintptr_t stop;
    size_t b = vkrk_runs(v, 16, 0, 3 * PG, r, 8, &n, &stop);
    CHECK(b == 3 * PG && n == 1 && r[0].lo == 2 * PG && r[0].hi == 5 * PG && stop == 5 * PG, "3 pages of budget: %zu bytes, %d runs, [%#lx, %#lx), stop %#lx",
          b, n, (unsigned long)r[0].lo, (unsigned long)r[0].hi, (unsigned long)stop);
    // the next pass: the region's window from the cursor, the rest of the vector
    vkrk_reg reg = {0, 16 * PG}; uintptr_t lo, hi;
    int i = vkrk_window(&reg, 1, stop, 16 * PG, &lo, &hi);
    CHECK(i == 0 && lo == 5 * PG && hi == 16 * PG, "resumes at the cut: [%#lx, %#lx)", (unsigned long)lo, (unsigned long)hi);
    b = vkrk_runs(v + lo / PG, (hi - lo) / PG, lo, 5 * PG, r, 8, &n, &stop);
    CHECK(b == 5 * PG && n == 2 && r[0].lo == 5 * PG && r[0].hi == 8 * PG && r[1].lo == 10 * PG && r[1].hi == 12 * PG && stop == 12 * PG,
          "second pass: %zu bytes in %d runs, stop %#lx", b, n, (unsigned long)stop);
    // a budget spent exactly at a run's end stops at the next missing page, not past it
    b = vkrk_runs(v, 16, 0, 6 * PG, r, 8, &n, &stop);
    CHECK(b == 6 * PG && n == 1 && stop == 10 * PG, "budget spent at a run's end: stop %#lx", (unsigned long)stop);
    // no budget left: nothing taken, the cursor stays at the first missing page
    b = vkrk_runs(v, 16, 0, 0, r, 8, &n, &stop);
    CHECK(b == 0 && n == 0 && stop == 2 * PG, "no budget: %zu bytes, stop %#lx", b, (unsigned long)stop);
    // the run array full: the pass stops at the run it could not write
    fill(v, 16, ".#.#.#.#########");
    b = vkrk_runs(v, 16, 0, 64 * PG, r, 2, &n, &stop);
    CHECK(b == 2 * PG && n == 2 && stop == 4 * PG, "two runs at most: %zu bytes, stop %#lx", b, (unsigned long)stop);
}

// Regions in order; one removed between passes: the cursor in it moves on to the next region, never into the removed range
static void test_regions(void) {
    vkrk_reg a[3] = {{0x10000, 0x20000}, {0x40000, 0x60000}, {0x80000, 0x90000}};
    uintptr_t lo, hi;
    int i = vkrk_window(a, 3, 0, 0x8000, &lo, &hi); CHECK(i == 0 && lo == 0x10000 && hi == 0x18000, "first window: %d [%#lx, %#lx)", i, (unsigned long)lo, (unsigned long)hi);
    i = vkrk_window(a, 3, 0x20000, 0x8000, &lo, &hi); CHECK(i == 1 && lo == 0x40000, "the gap is skipped: %d %#lx", i, (unsigned long)lo);
    i = vkrk_window(a, 3, 0x50000, 0x8000, &lo, &hi); CHECK(i == 1 && lo == 0x50000 && hi == 0x58000, "inside a region: %d [%#lx, %#lx)", i, (unsigned long)lo, (unsigned long)hi);
    vkrk_reg b[2] = {a[0], a[2]};   // the second region went away (its pool finalized) while the cursor was in it
    i = vkrk_window(b, 2, 0x50000, 0x8000, &lo, &hi); CHECK(i == 1 && lo == 0x80000 && hi == 0x88000, "removed region: on to the next, %d [%#lx, %#lx)", i, (unsigned long)lo, (unsigned long)hi);
    vkrk_reg c[1] = {a[0]};   // and the last one too: wraps to the first
    i = vkrk_window(c, 1, 0x50000, 0x8000, &lo, &hi); CHECK(i == 0 && lo == 0x10000, "removed at the end: wraps, %d %#lx", i, (unsigned long)lo);
    vkrk_reg d[2] = {{0x30000, 0x30000}, {0x50000, 0x51000}};   // an empty region is never a window
    i = vkrk_window(d, 2, 0, 0x8000, &lo, &hi); CHECK(i == 1 && lo == 0x50000 && hi == 0x51000, "empty region skipped: %d %#lx", i, (unsigned long)lo);
    CHECK(vkrk_window(d, 0, 0, 0x8000, &lo, &hi) == -1, "no regions");
    CHECK(vkrk_window(a, 3, 0, 100, &lo, &hi) == -1, "a window under a page");
}

// A pool's pages stay in memory at its move to the file only with room for the file's copy beside them and the floor left over
static void test_keep_at_move(void) {
    CHECK(vkrk_keep_at_move(5000, 217ull << 20, 2048), "5000 MiB available, a 217 MiB pool, floor 2048: kept");
    CHECK(!vkrk_keep_at_move(2200, 217ull << 20, 2048), "2200 MiB available: the copy would leave 1983 MiB, under the floor: dropped");
    CHECK(vkrk_keep_at_move(2265, 217ull << 20, 2048) && !vkrk_keep_at_move(2264, 217ull << 20, 2048), "the border is the floor after the copy");
    CHECK(!vkrk_keep_at_move(4000, 2900ull << 20, 2048), "a 2.9 GiB pool with 4000 MiB available: dropped (it doubled the pool's RAM during the copy)");
    CHECK(!vkrk_keep_at_move(-1, 4096, 2048), "MemAvailable unknown: dropped");
    CHECK(!vkrk_keep_at_move(16000, 4096, 0), "floor 0: never kept");
    CHECK(vkrk_keep_at_move(2049, 1, 2048) && !vkrk_keep_at_move(2048, 1, 2048), "a part of a MiB counts as one");
}

static void test_cooling(void) {
    CHECK(vkrk_cool_active(4095, 4096) && vkrk_cool_active(0, 4096), "cool below the threshold");
    CHECK(!vkrk_cool_active(4096, 4096) && !vkrk_cool_active(4097, 4096), "cooling stops at the threshold");
    CHECK(!vkrk_cool_active(-1, 4096), "MemAvailable unknown: cooling stays off");
    CHECK(!vkrk_cool_active(0, 0), "threshold 0: cooling disabled");
    CHECK(vkrk_cool_budget(256, 4) == (64u << 20), "256 MiB/s gives 64 MiB per pass");
    CHECK(vkrk_cool_budget(1, 4) == (256u << 10), "a small rate caps the window");
    CHECK(vkrk_cool_budget(1, 3) == 85 * PG, "round the pass budget down to whole pages");
    CHECK(vkrk_cool_budget(0, 4) == 0, "rate 0: no cooling budget");
}

static void test_file_copies(void) {
    _Atomic uint64_t bits[2] = {0};
    vkfb_pages p = {PG, 129 * PG, bits};
    vkfb_mark(&p, PG, 129 * PG, 1);
    CHECK(vkfb_covered(&p, PG - 1, 130 * PG) == 128 * PG, "clip to the guest block");
    CHECK(vkfb_covered(&p, 65 * PG - 3, 7) == 7, "copy across words");
    vkfb_mark(&p, 64 * PG, 66 * PG, 0);
    CHECK(!vkfb_covered(&p, 65 * PG - 3, 7) && vkfb_covered(&p, 64 * PG - 1, 2 * PG + 3) == 3, "placed hole");
    CHECK(vkfb_covered(&p, PG + 1, 1) == 1 && !vkfb_covered(&p, PG + 1, 0), "small copies");
    size_t skip = 0;
    CHECK(vkfb_short_run(3, &skip) && !vkfb_short_run(4, &skip) && vkfb_short_run(1, &skip) && skip == 4 * PG, "two short runs in one copy");
}

int main(void) {
    test_file_copies();
    test_keep_at_move();
    test_cooling();
    test_all_resident();
    test_run_in_middle();
    test_window_borders();
    test_budget();
    test_regions();
    if (g_fail) { printf("t_android_reskeep: %d failures\n", g_fail); return 1; }
    printf("t_android_reskeep: ok\n");
    return 0;
}
