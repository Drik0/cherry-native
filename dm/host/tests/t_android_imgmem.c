// The image memory blocks' extent allocator (dm/gfx/vk_android/vka_extents.h): allocations never overlap, keep their alignment, take exactly their units, fill a block,
// and merge back to one free extent whatever the order they are given back in
#include <stdio.h>
#include "../../gfx/vk_android/vka_extents.h"
#include "../../gfx/vk_android/vka_imgspare.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define UNITS 262144u   // a 64 MiB block of 256-byte units

static uint8_t owner[UNITS];
typedef struct { int64_t u; uint32_t n; } run;
static run live[UNITS];

// Spare image memory (vka_imgspare.h): the smallest of the type that fits with at most an eighth lost, a byte cap, the oldest first out
static void spares(void) {
    enum { CAP = 1000 };
    vksp_tab s = {0};
    CHECK(!vksp_take(&s, 1, 8).mem && !vksp_pop(&s, 0).mem && !vksp_old(&s, 100, 0).mem, "an empty list gives nothing");
    CHECK(vksp_put(&s, (vksp_ent){.mem = 1, .size = 450, .t = 10, .type = 1}, CAP) && vksp_put(&s, (vksp_ent){.mem = 2, .size = 400, .t = 20, .type = 1}, CAP)
          && vksp_put(&s, (vksp_ent){.mem = 3, .size = 100, .t = 30, .type = 2}, CAP) && s.bytes == 950, "kept (%llu bytes)", (unsigned long long)s.bytes);
    CHECK(!vksp_put(&s, (vksp_ent){.mem = 4, .size = 51, .t = 40, .type = 1}, CAP) && s.n == 3, "no room past the cap");
    CHECK(!vksp_put(&s, (vksp_ent){.mem = 4, .size = CAP + 1, .t = 40, .type = 1}, CAP), "nor for one over the cap");
    CHECK(!vksp_take(&s, 1, 355).mem, "450 and 400 lose more than an eighth of 355");
    CHECK(!vksp_take(&s, 2, 101).mem && !vksp_take(&s, 3, 100).mem, "too small, or another type");
    vksp_ent e = vksp_take(&s, 1, 400);
    CHECK(e.mem == 2 && e.size == 400 && s.n == 2 && s.bytes == 550, "the smallest that fits (%llu)", (unsigned long long)e.mem);
    CHECK(!vksp_old(&s, 39, 30).mem && s.n == 2, "the oldest is 29 old");
    CHECK(vksp_old(&s, 40, 30).mem == 1 && s.n == 1 && s.bytes == 100, "and goes at 30");
    CHECK(vksp_pop(&s, 0).mem == 3 && !s.n && !s.bytes, "emptied");
    for (int i = 0; i < VKSP_N; i++) CHECK(vksp_put(&s, (vksp_ent){.mem = 1, .size = 1}, CAP), "entry %d", i);
    CHECK(!vksp_put(&s, (vksp_ent){.mem = 1, .size = 1}, CAP) && s.n == VKSP_N, "a full list");
}

int main(void) {
    const uint64_t mb = 1u << 20;
    CHECK(vksp_block_default(0, UINT32_MAX) == 64 && vksp_block_default(1, UINT32_MAX) == 8, "Off and On keep their block sizes");
    CHECK(vksp_block_default(2, 4096) == 8 && vksp_block_default(2, UINT32_MAX) == 4, "Strong uses smaller blocks only with allocation headroom");
    CHECK(vksp_block_bytes(2) == 64 * mb && vksp_block_bytes(4) == 4 * mb && vksp_block_bytes(8) == 8 * mb
          && vksp_block_bytes(32) == 32 * mb && vksp_block_bytes(3) == 64 * mb && vksp_block_bytes(-1) == 64 * mb, "valid sizes and invalid override");
    CHECK(vksp_block_fits(4 * mb - 1, 4096, 4 * mb) && !vksp_block_fits(4 * mb, 4096, 4 * mb), "4 MiB boundary");
    CHECK(vksp_block_fits(3 * mb, 4 * mb, 8 * mb) && !vksp_block_fits(4 * mb, 4096, 8 * mb)
          && !vksp_block_fits(3 * mb, 8 * mb, 64 * mb), "unchanged large-block rules");
    spares();
    // Two block lists (vksp_blk_takes): a block of textures takes no target and the reverse, an empty block either, and with the lists not apart (-1) every block takes all
    CHECK(vksp_blk_takes(0, 0, 0) && vksp_blk_takes(1, 0, 1) && !vksp_blk_takes(0, 0, 1) && !vksp_blk_takes(1, 0, 0), "a block keeps its kind");
    CHECK(vksp_blk_takes(0, 1, 1) && vksp_blk_takes(1, 1, 0), "an empty block takes either kind");
    CHECK(vksp_blk_takes(0, 0, -1) && vksp_blk_takes(1, 0, -1), "one list: any block");
    // The two spare lists (vksp_class), and a streamed texture's memory handed on: freed, taken by the next of its size, not by another size or type
    { const uint64_t M = 1 << 20;
      CHECK(vksp_class(3 * M, 4 * M, 128 * M) < 0 && vksp_class(4 * M, 4 * M, 128 * M) == 0 && vksp_class(127 * M, 4 * M, 128 * M) == 0 && vksp_class(128 * M, 4 * M, 128 * M) == 1, "none, small, large");
      vksp_tab s = {0};
      CHECK(vksp_put(&s, (vksp_ent){.mem = 7, .size = 16 * M, .t = 1, .type = 0}, 96 * M), "a freed 16 MiB texture is kept");
      CHECK(!vksp_take(&s, 0, 12 * M).mem && !vksp_take(&s, 1, 16 * M).mem, "not for a 12 MiB one (a quarter lost) nor another memory type");
      CHECK(vksp_take(&s, 0, 16 * M).mem == 7 && !s.n && !vksp_take(&s, 0, 16 * M).mem, "the next 16 MiB one takes it, once");
      for (int i = 0; i < 6; i++) CHECK(vksp_put(&s, (vksp_ent){.mem = 10 + (uint64_t)i, .size = 16 * M, .t = (uint64_t)i}, 96 * M), "six fit 96 MiB");
      CHECK(!vksp_put(&s, (vksp_ent){.mem = 99, .size = 16 * M, .t = 9}, 96 * M) && s.bytes == 96 * M, "a seventh does not: the caller frees the oldest"); }
    vke_list l; CHECK(vke_init(&l, UNITS), "init");
    CHECK(vke_empty(&l) && l.nf == 1, "a new block is one free extent");
    int64_t u = vke_alloc(&l, UNITS, 1); CHECK(u == 0, "the whole block at 0 (%lld)", (long long)u);
    CHECK(vke_alloc(&l, 1, 1) < 0 && l.nf == 0, "a full block has no unit");
    vke_free(&l, 0, UNITS); CHECK(vke_empty(&l) && l.nf == 1, "and is one extent again");
    // exact sizes: 7 units take 7, and the next allocation starts right after
    int64_t a = vke_alloc(&l, 7, 1), b = vke_alloc(&l, 9, 1), c = vke_alloc(&l, 16, 16);
    CHECK(a == 0 && b == 7 && c == 16, "first fit, exact sizes, alignment (%lld %lld %lld)", (long long)a, (long long)b, (long long)c);
    CHECK(l.used == 32, "32 units used (%u)", l.used);
    vke_free(&l, 7, 9);
    CHECK(vke_free(&l, 7, 9) == -2 && vke_free(&l, 8, 2) == -2 && l.used == 23, "a double free or a range inside a free extent is refused, used unchanged (%u)", l.used);
    vke_free(&l, 0, 7); vke_free(&l, 16, 16); CHECK(vke_empty(&l) && l.nf == 1, "freed in any order, merged");
    // random sizes and alignments, random order
    int n = 0; srand(7); uint64_t used = 0;
    for (int step = 0; step < 300000; step++) {
        if (n && (rand() % 3 == 0)) {
            int j = rand() % n; run r = live[j]; live[j] = live[--n];
            for (uint32_t x = 0; x < r.n; x++) owner[r.u + x] = 0;
            CHECK(vke_free(&l, (uint32_t)r.u, r.n) == 0, "free"); used -= r.n;
        } else {
            uint32_t sz = 1 + (uint32_t)(rand() % (rand() % 8 ? 64 : 4096)), al = 1u << (rand() % 7);
            int64_t x = vke_alloc(&l, sz, al);
            if (x < 0) continue;
            CHECK(x % al == 0 && x + sz <= UNITS, "%u units at %lld, alignment %u", sz, (long long)x, al);
            for (uint32_t y = 0; y < sz; y++) { if (owner[x + y]) { CHECK(0, "unit %lld given twice", (long long)(x + y)); break; } owner[x + y] = 1; }
            live[n++] = (run){x, sz}; used += sz;
        }
        if (fails > 10) break;
    }
    CHECK(used == l.used, "used units %u, counted %llu", l.used, (unsigned long long)used);
    for (uint32_t i = 1; i < l.nf; i++) CHECK(l.f[i - 1].a + l.f[i - 1].n < l.f[i].a, "free extents sorted and apart (%u)", i);
    while (n) { run r = live[--n]; vke_free(&l, (uint32_t)r.u, r.n); }
    CHECK(vke_empty(&l) && l.nf == 1 && l.f[0].a == 0 && l.f[0].n == UNITS, "everything given back leaves one free extent");
    vke_fini(&l);
    printf("t_android_imgmem: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
