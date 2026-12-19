// An LZ4B file of a NUP package read in place (nup_image.h: nup_z_open, nup_z_read, nup_z_close): a container made here, with LZ4 blocks, raw blocks and a short last
// block, read in random ranges by several threads and compared; damaged tables and blocks refused.
// With "<file>.nup:<selector> [largest MiB]" it reads a real package instead: opens every LZ4B file, and prints "<sha256> <path>" for those up to that size, to be checked against the package's TOC.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LOG(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define LOGQ(g, ...) LOG(__VA_ARGS__)
#include "../nup_image.h"
void nx_sha256(const void *p, size_t n, uint8_t out[32]);   // dm/peanuts/import/nx_crypto.c
void plat_sha256(const void *p, size_t n, uint8_t out[32]) { nx_sha256(p, n, out); }

#define BS 1024u
#define SIZE (BS * 700 + 333)
static uint8_t g_data[SIZE], g_file[SIZE * 2 + 8192]; static size_t g_len; static romfs_img g_img; static int bad, checks;
static void ck(const char *what, int ok) { checks++; if (!ok) { bad++; printf("FAIL: %s\n", what); } }
// One block: its first 64 bytes as literals, then a match at distance 64 (or 3: overlapping) for all but the last 5 bytes, which are literals
static size_t pack(const uint8_t *s, size_t n, size_t dist, uint8_t *d) {
    size_t o = 0, ml = n - 64 - 5 - 4, r;
    d[o++] = 0xFF; d[o++] = 64 - 15; memcpy(d + o, s, 64); o += 64;
    d[o++] = (uint8_t)dist; d[o++] = 0;
    for (r = ml - 15; r >= 255; r -= 255) d[o++] = 255;
    d[o++] = (uint8_t)r; d[o++] = 0x50; memcpy(d + o, s + n - 5, 5);
    return o + 5;
}
static void *reader(void *arg) {
    uint64_t x = 88172645463325252ull * ((uintptr_t)arg + 1); static _Atomic int nbad; uint8_t *b = malloc(200000);
    for (int i = 0; i < 20000; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        uint64_t off = x % SIZE, n = (x >> 32) % (i & 7 ? 3000 : 200000); if (n > SIZE - off) n = SIZE - off;
        char why[200] = "";
        if (!nup_z_read(&g_img, 0, off, b, n, why, sizeof why) || memcmp(b, g_data + off, n)) nbad++;
    }
    free(b); return (void *)(intptr_t)nbad;
}
static void write_file(void) { if (pwrite(g_img.fd, g_file, g_len, 0) != (ssize_t)g_len) abort(); }
static nup_aux *fresh(void) {
    nup_aux *a = calloc(1, sizeof *a); a->z = calloc(1, sizeof *a->z); a->nz = 1; a->block_min = 1;
    pthread_mutex_init(&a->lock, NULL); pthread_cond_init(&a->cv, NULL); pthread_mutex_init(&a->blk_lock, NULL); pthread_cond_init(&a->blk_cv, NULL);
    a->z[0] = (nup_z){.off = 16, .stored = g_len - 16, .size = SIZE, .codec = 2}; g_img.aux = a; return a;
}
static int real(const char *spec, uint64_t most) {
    char why[300] = ""; romfs_img *m = nup_image_open(spec, why, sizeof why); if (!m) { printf("%s\n", why); return 1; }
    nup_aux *a = m->aux; uint64_t t0 = dm_now_ns_nup(), no = 0, sz = 0;
    for (uint64_t i = 0; i < a->nz; i++) if (nup_z_inplace(a, &a->z[i])) { if (!nup_z_open(m, i, why, sizeof why)) { printf("FAIL open: %s\n", why); return 1; } no++; sz += a->z[i].size; }
    fprintf(stderr, "%llu LZ4B files, %.1f GiB, opened in %.0f ms\n", (unsigned long long)no, sz / 1073741824.0, (dm_now_ns_nup() - t0) / 1e6);
    uint8_t *b = malloc(1 << 20); uint64_t done = 0, ns = 0;
    for (uint64_t k = 0; k < m->n; k++) {
        const img_ent *x = &m->e[k]; if (!x->type || !(x->flags & IMG_ENT_ZSTD) || !nup_z_inplace(a, &a->z[x->a]) || x->b > most << 20) continue;
        FILE *p = popen("sha256sum | cut -c1-64 | tr -d '\\n'", "w");
        for (uint64_t o = 0; o < x->b; o += 1 << 20) { size_t n = x->b - o < 1 << 20 ? x->b - o : 1 << 20; uint64_t t = dm_now_ns_nup();
            if (!nup_z_read(m, x->a, o, b, n, why, sizeof why)) { printf("FAIL read: %s\n", why); return 1; } ns += dm_now_ns_nup() - t; done += n; fwrite(b, 1, n, p); }
        fflush(stdout); pclose(p); printf(" %.*s\n", x->nlen, m->names + x->name); fflush(stdout);
    }
    fprintf(stderr, "%.1f GiB read at %.0f MiB/s\n", done / 1073741824.0, done / 1048576.0 / (ns / 1e9)); romfs_image_close(m); return 0;
}
int main(int argc, char **argv) {
    if (argc > 1) return real(argv[1], argc > 2 ? strtoull(argv[2], NULL, 0) : 64);
    uint64_t nb = (SIZE + BS - 1) / BS, o = 16 + 8 * (nb + 1), tab[800]; uint32_t lg = 10; unsigned x = 1;
    uint8_t *f = g_file + 16;
    for (uint64_t k = 0; k < nb; k++) {
        size_t n = SIZE - k * BS < BS ? SIZE - k * BS : BS; uint8_t *s = g_data + k * BS; int kind = k % 3; size_t dist = kind == 1 ? 3 : 64;
        for (size_t i = 0; i < n; i++) s[i] = (kind == 0 || i < 64 || i >= n - 5) ? (uint8_t)((x = x * 1103515245u + 12345u) >> 16) : s[i - dist];
        tab[k] = o;
        if (kind == 0) { memcpy(f + o, s, n); o += n; } else o += pack(s, n, dist, f + o);
    }
    tab[nb] = o; memcpy(f, "LZ4B", 4); memcpy(f + 4, &lg, 4); memcpy(f + 8, &nb, 8); memcpy(f + 16, tab, 8 * (nb + 1)); g_len = 16 + o;
    char path[] = "/tmp/lz4b-XXXXXX"; g_img.fd = mkstemp(path); unlink(path); write_file();
    nup_aux *a = fresh(); char why[200] = ""; uint8_t *b = malloc(SIZE);
    ck("open", nup_z_open(&g_img, 0, why, sizeof why) && a->z[0].tab && !a->z[0].buf);
    ck("the whole file", nup_z_read(&g_img, 0, 0, b, SIZE, why, sizeof why) && !memcmp(b, g_data, SIZE));
    ck("a read past the end is refused", !nup_z_read(&g_img, 0, SIZE - 4, b, 5, why, sizeof why));
    pthread_t t[8]; for (uintptr_t i = 0; i < 8; i++) pthread_create(&t[i], NULL, reader, (void *)i);
    void *r; intptr_t nbad = 0; for (int i = 0; i < 8; i++) { pthread_join(t[i], &r); nbad += (intptr_t)r; }
    ck("random ranges from 8 threads", !nbad);
    uint32_t pins = 0; for (int i = 0; i < NUP_BLKS; i++) pins += a->blk[i].pins + a->blk[i].loading; ck("no block is left held", !pins);
    nup_z_close(&g_img, 0);
    nup_aux_free(a); a = fresh(); a->block_min = 0;   // the whole-file way gives the same bytes
#ifdef DM_NUP_ZSTD
    ck("decompressed whole", nup_z_read(&g_img, 0, 0, b, SIZE, why, sizeof why) && !memcmp(b, g_data, SIZE) && !a->z[0].tab);
#endif
    nup_aux_free(a); a = fresh(); f[tab[4]] = 0xF0; f[tab[4] + 1] = 255; memset(f + tab[4] + 2, 255, 40); write_file();
    ck("a damaged block fails its reads", !nup_z_read(&g_img, 0, 4 * BS, b, 10, why, sizeof why) && strstr(why, "block 4"));
    ck("the block before it still reads", nup_z_read(&g_img, 0, 3 * BS, b, BS, why, sizeof why) && !memcmp(b, g_data + 3 * BS, BS));
    ck("and it fails again, not served from the cache", !nup_z_read(&g_img, 0, 4 * BS, b, 10, why, sizeof why));
    nup_aux_free(a); a = fresh(); uint64_t w = 1ull << 60; memcpy(f + 16 + 8 * 9, &w, 8); write_file();
    ck("a table out of its extent is refused at open", !nup_z_open(&g_img, 0, why, sizeof why) && !a->z[0].loading);
    nup_aux_free(a); free(b);
    printf("%s: %d of %d checks passed\n", bad ? "FAILED" : "ok", checks - bad, checks); return bad != 0;
}
