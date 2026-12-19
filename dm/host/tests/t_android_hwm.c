// The recent peak (dm/gfx/vk_android/vka_hwm.h): held for the window and the one after it, then it falls to what is noted since
#include <stdio.h>
#include "../../gfx/vk_android/vka_hwm.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    CHECK(vkhw_upload_mb(NAN, 0, 64, VKHW_LOAD_BATCH_MB) == 64 && vkhw_upload_mb(NAN, 0, 256, VKHW_LOAD_INFLIGHT_MB) == 256, "normal batch and in-flight thresholds");
    CHECK(vkhw_upload_mb(NAN, 1, 64, VKHW_LOAD_BATCH_MB) == 16 && vkhw_upload_mb(NAN, 1, 256, VKHW_LOAD_INFLIGHT_MB) == 32, "smaller thresholds during loads");
    CHECK(vkhw_upload_mb(0, 1, 64, VKHW_LOAD_BATCH_MB) == 0 && vkhw_upload_mb(88, 1, 256, VKHW_LOAD_INFLIGHT_MB) == 88, "respect explicit thresholds");
    CHECK(vkhw_upload_mb(NAN, 1, 256, VKHW_LOAD_INFLIGHT_MB) >= 4 + 16, "room for a 16 MiB batch in two padded staging blocks");
    vkhw h = {{0, 0}, 1000};
    CHECK(vkhw_note(&h, 1000, 100, 50) == 50, "first note");
    CHECK(vkhw_note(&h, 1050, 100, 20) == 50, "a lower note in the same window keeps the peak");
    CHECK(vkhw_note(&h, 1120, 100, 10) == 50, "next window: the last window's peak still counts");
    CHECK(vkhw_note(&h, 1230, 100, 10) == 10, "two windows on: the old peak is gone");
    CHECK(vkhw_note(&h, 1240, 100, 70) == 70, "a higher note raises it at once");
    CHECK(vkhw_note(&h, 1600, 100, 5) == 5, "after a long quiet span nothing old is kept");
    const uint64_t mb = 1u << 20;
    for (int saver = 0; saver <= 2; saver++) {
        uint64_t small = (saver == 2 ? 4 : 16) * mb;
        CHECK(vkhw_block_bytes(saver, 0, 1) == 16 * mb, "a growing submission takes standard blocks");
        CHECK(vkhw_block_bytes(saver, 1, 1) == small, "small request");
        CHECK(vkhw_block_bytes(saver, 1, mb) == small, "small request threshold");
        CHECK(vkhw_block_bytes(saver, 1, mb + 1) == 16 * mb, "larger requests still take the normal block");
        CHECK(vkhw_block_bytes(saver, 1, 16 * mb) == 16 * mb, "full standard block");
        CHECK(vkhw_block_bytes(saver, 1, 16 * mb + 1) == 16 * mb + 65536, "oversized blocks round to 64 KiB");
        CHECK(vkhw_block_bytes(saver, 1, 144 * mb) == 144 * mb, "aligned large upload");
    }
    uint64_t room = 0, bytes = 0;
    for (int i = 0; i < 6; i++) {   // a batch of 2.25 MiB layers
        uint64_t n = 9 * mb / 4;
        if (room < n) { room = vkhw_block_bytes(2, !bytes, n); bytes += room; }
        room -= n;
    }
    CHECK(bytes == 16 * mb, "consecutive large layers share one standard block");
    CHECK(vkhw_block_bytes(2, 1, 64) == 4 * mb && vkhw_block_bytes(2, 0, 3 * mb) == 16 * mb, "mixed sizes");
    CHECK(vkhw_block_bytes(2, 1, 64) == 4 * mb && vkhw_block_bytes(0, 1, 64) == 16 * mb, "live change on the next submission");
    for (unsigned peak = 0; peak <= 160; peak += 16)
        for (unsigned idle = 0; idle <= 160; idle += 16)
            for (unsigned size = 16; size <= 80; size += 16) {
                int usual = idle + size <= peak || (size <= 16 && idle + size <= 64);
                CHECK(vkhw_keep(idle * mb, size * mb, peak * mb, -1) == usual, "no override preserves the normal policy");
                CHECK(vkhw_keep(idle * mb, size * mb, peak * mb, 32) == (usual && idle + size <= 32), "32 MiB caps both the floor and the peak");
            }
    CHECK(!vkhw_keep(0, 16 * mb, 64 * mb, 0), "zero keeps no retired blocks");
    CHECK(vkhw_keep(0, 16 * mb, 0, 16), "one standard block fits exactly");
    CHECK(!vkhw_keep(0, 32 * mb, 0, 64), "a cap never extends the lifetime of an oversized block");
    printf("t_android_hwm: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
