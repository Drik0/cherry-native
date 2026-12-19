// A NUP container (github.com/a55uka/nup, SPEC.md 1.0-draft; android/NUP.md) as a RomFS image: one package's RomFS subtree is turned into the
// in-memory index a DMROMFS1 image has (romfs_image.h), so hle_fs.c's lookups, listings and sizes are the same code for both.
//
// Naming: "<file>.nup", "<file>.nup:<selector>" or "<file>.nup:<selector>/romfs", the selector being base, program/1, update/<decimal version> or
// addon/<16 hex digits>; with none, the highest-version update's RomFS, else the base's. The host's own add-on mounts use "aoc/<index>": the addon
// package whose title ID's low 12 bits are the index (pack_android.py's index, tid - application - 0x1000).
//
// Files: a raw file (codec 0) is an image entry like a DMROMFS1 file (a = its extent's offset in the .nup, b = its size) and is read with pread.
// A zstd file (codec 1, one frame for the whole file) has IMG_ENT_ZSTD set, a = its index in the image's nup_z table; it is decompressed whole
// into memory when the game opens it and kept while it is open, then in a small least-recently-used cache (DM_NUP_CACHE_MB, default 128: memory is tight on the phone, MKW runs with under 700 MB free, and a file decompresses again in milliseconds).
// The largest compressed file in Donkey Kong Bananza is 53 MiB and only 8 are over 16 MiB, so whole-file buffers stay small; a cache on disk
// would have given back what compression saved (5.6 GiB of compressed files that shrink by 13 %).
// A large file (DM_NUP_DISK_MB, default 64 MiB and more; 0 = none) is decompressed by streaming into an unlinked temporary file ($TMPDIR, the app's
// cache folder on Android) and mapped read-only: its pages are the file's (clean page cache the kernel reclaims under pressure, read in again when
// touched), not anonymous memory, and it is decompressed once for the image's life. Pokemon Pokopia's 0x38f972af.fdata is 2.38 GiB: decompressed
// into memory it took 2.38 GiB of anonymous memory for as long as it was open, and the extent's 2.4 GiB buffer beside it while it was decompressed
// (12.5 GB resident at boot with the placed pools, killed by the low-memory killer). Without a temporary file it falls back to memory, as before.
// An LZ4B file (codec 2) of 1 MiB and more is neither: it is read in place, block by block (nup_z_open).
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "romfs_image.h"
#include "nsp_toc.h"
#include "plat/plat.h"

// zstd's decompressor (dm/third_party/zstd/zstddeclib.c): DM_NUP_ZSTD is defined where it is linked (the Android host, android/host/CMakeLists.txt,
// and the unit tests). Without it (the Mac and iOS hosts) a compressed file fails to open with a red line (nup_z_get); raw files read as usual
#ifdef DM_NUP_ZSTD
size_t ZSTD_decompress(void *dst, size_t dst_cap, const void *src, size_t src_size);
unsigned ZSTD_isError(size_t code);
const char *ZSTD_getErrorName(size_t code);
typedef struct ZSTD_DCtx_s ZSTD_DStream;
typedef struct ZSTD_inBuffer_s { const void *src; size_t size; size_t pos; } ZSTD_inBuffer;
typedef struct ZSTD_outBuffer_s { void *dst; size_t size; size_t pos; } ZSTD_outBuffer;
ZSTD_DStream *ZSTD_createDStream(void);
size_t ZSTD_freeDStream(ZSTD_DStream *zds);
size_t ZSTD_decompressStream(ZSTD_DStream *zds, ZSTD_outBuffer *output, ZSTD_inBuffer *input);
#endif
#include <sys/mman.h>
#include <time.h>
static inline uint64_t dm_now_ns_nup(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

#define IMG_ENT_ZSTD 4   // in memory only (a NUP image): a = index in nup_z
#define NUP_NONE 0xFFFFFFFFu

typedef struct {
    uint64_t off, stored, size;
    uint8_t codec;         // 1 zstd, 2 LZ4B (nup_lz4b)
    uint8_t *buf;          // the decompressed file, or NULL
    uint8_t mapped;        // buf is a read-only map of a temporary file (a large file): kept for the image's life, not in the cache's budget
    uint32_t refs;         // opens holding buf
    uint8_t loading;       // a thread is decompressing it (the others wait on nup_aux.cv)
    uint64_t used;         // LRU stamp
    uint8_t lg; uint64_t *tab;   // an LZ4B file read in place (nup_z_open): log2 of the block size and the blocks' offsets, kept for the image's life
} nup_z;
typedef struct { uint64_t zi, k, used; uint8_t *buf; size_t cap; uint32_t pins; uint8_t valid, loading; } nup_blk;   // a decoded LZ4B block: block k of file zi
#define NUP_BLKS 128
typedef struct {
    pthread_mutex_t lock; pthread_cond_t cv;
    uint64_t nz, held, budget, clock, disk_min, ndec;   // disk_min: files of this size and more go to a temporary file (0: none); ndec: decompressions
    nup_z *z;
    uint64_t block_min;    // LZ4B files of this size and more are read by blocks (0: none)
    pthread_mutex_t blk_lock; pthread_cond_t blk_cv; uint64_t blk_clock; nup_blk blk[NUP_BLKS];
    char what[160];        // "<file> package <selector>", for messages
} nup_aux;

static uint32_t nup_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t nup_u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

// Codec 2, written by other NUP packers: an "LZ4B" container. "LZ4B", u32 log2 of the block size (16: 64 KiB), u64 the block count n, then n + 1 u64
// offsets from the container's start (the last one its end). Block k holds min(block size, size - k * block size) bytes; a block stored at exactly that
// length is raw, any other one is one LZ4 block (no frame). Checked against real files: the content matches the TOC's SHA-256 (Lz4b.java, nup.py _Lz4b)
static size_t nup_lz4_block(const uint8_t *src, size_t n, uint8_t *dst, size_t cap) {
    const uint8_t *p = src, *end = src + n; size_t o = 0;
    while (p < end) {
        unsigned t = *p++; size_t lit = t >> 4;
        if (lit == 15) { unsigned b; do { if (p >= end) return (size_t)-1; b = *p++; lit += b; } while (b == 255); }
        if (lit > (size_t)(end - p) || lit > cap - o) return (size_t)-1;
        memcpy(dst + o, p, lit); p += lit; o += lit;
        if (p >= end) break;   // the last sequence has literals only
        if (end - p < 2) return (size_t)-1;
        size_t dist = (size_t)p[0] | (size_t)p[1] << 8; p += 2;
        size_t ml = (t & 15) + 4;
        if ((t & 15) == 15) { unsigned b; do { if (p >= end) return (size_t)-1; b = *p++; ml += b; } while (b == 255); }
        if (!dist || dist > o || ml > cap - o) return (size_t)-1;
        if (dist >= 8 && cap - o >= ml + 8) { for (size_t i = 0; i < ml; i += 8) memcpy(dst + o + i, dst + o + i - dist, 8); o += ml; }   // 8 bytes at a time (up to 7 past the match, inside dst, written over next)
        else for (size_t i = 0; i < ml; i++, o++) dst[o] = dst[o - dist];   // (an overlapping match repeats, byte by byte)
    }
    return o;
}
// Decodes the LZ4B extent [off, off+stored) of a file of size bytes into out (size bytes), or, with out NULL, by pwrite into tfd. 0, or an errno with why set
static int nup_lz4b(int fd, uint64_t off, uint64_t stored, uint64_t size, uint8_t *out, int tfd, char *why, size_t wn) {
    uint8_t h[16]; uint64_t *offs = NULL; uint8_t *cb = NULL, *db = NULL; int e = 0;
    if (stored < 16 || !romfs_image_read(fd, h, 16, (off_t)off)) { snprintf(why, wn, "LZ4B: cannot read the extent's header"); return EIO; }
    uint32_t lg = nup_u32(h + 4); uint64_t nb = nup_u64(h + 8);
    if (memcmp(h, "LZ4B", 4) || lg < 10 || lg > 24) { snprintf(why, wn, "LZ4B: the extent at 0x%llx is not an LZ4B container", (unsigned long long)off); return EIO; }
    uint64_t bs = 1ull << lg;
    if (nb != (size + bs - 1) / bs || 16 + 8 * (nb + 1) > stored) { snprintf(why, wn, "LZ4B: %llu blocks for %llu bytes", (unsigned long long)nb, (unsigned long long)size); return EIO; }
    if (!(offs = malloc((size_t)(8 * (nb + 1)))) || !(cb = malloc((size_t)bs * 2 + 64)) || !(db = malloc((size_t)bs))) { e = ENOMEM; snprintf(why, wn, "LZ4B: out of memory"); goto out; }
    if (!romfs_image_read(fd, offs, (size_t)(8 * (nb + 1)), (off_t)(off + 16))) { e = EIO; snprintf(why, wn, "LZ4B: cannot read the block table"); goto out; }
    for (uint64_t k = 0; k < nb; k++) {
        uint64_t a = nup_u64((uint8_t *)&offs[k]), b = nup_u64((uint8_t *)&offs[k + 1]), want = size - k * bs < bs ? size - k * bs : bs;
        if (b < a || b > stored || b - a > bs * 2 + 64) { e = EIO; snprintf(why, wn, "LZ4B: block %llu is outside its extent", (unsigned long long)k); break; }
        uint8_t *dst = out ? out + k * bs : db;
        if (b - a == want) { if (!romfs_image_read(fd, dst, (size_t)want, (off_t)(off + a))) { e = EIO; snprintf(why, wn, "LZ4B: cannot read block %llu", (unsigned long long)k); break; } }
        else {
            if (!romfs_image_read(fd, cb, (size_t)(b - a), (off_t)(off + a))) { e = EIO; snprintf(why, wn, "LZ4B: cannot read block %llu", (unsigned long long)k); break; }
            if (nup_lz4_block(cb, (size_t)(b - a), dst, (size_t)want) != want) { e = EIO; snprintf(why, wn, "LZ4B: block %llu does not decode to %llu bytes", (unsigned long long)k, (unsigned long long)want); break; }
        }
        if (!out) for (size_t w = 0; w < want;) { ssize_t r = pwrite(tfd, db + w, (size_t)want - w, (off_t)(k * bs + w)); if (r <= 0) { e = errno ? errno : EIO; snprintf(why, wn, "LZ4B: cannot write the temporary file (errno %d)", e); goto out; } w += (size_t)r; }
    }
out:
    free(offs); free(cb); free(db);
    return e;
}

static void nup_aux_free(void *p) {
    nup_aux *a = p; if (!a) return;
    for (uint64_t i = 0; i < a->nz; i++) { if (a->z[i].mapped) munmap(a->z[i].buf, a->z[i].size ? (size_t)a->z[i].size : 1); else free(a->z[i].buf); free(a->z[i].tab); }
    for (int i = 0; i < NUP_BLKS; i++) free(a->blk[i].buf);
    pthread_mutex_destroy(&a->blk_lock); pthread_cond_destroy(&a->blk_cv);
    free(a->z); pthread_mutex_destroy(&a->lock); pthread_cond_destroy(&a->cv); free(a);
}

// "<file>.nup[:<selector>[/romfs]]" → the file's path in file (NUL-terminated) and the selector in sel ("" for none, "/romfs" dropped). 0 for a
// spec that does not name a .nup.
static int nup_split(const char *spec, char *file, size_t fn, char *sel, size_t sn) {
    const char *c = NULL;
    for (const char *p = spec; *p; p++) if (!strncmp(p, ".nup:", 5) || !strncmp(p, ".nsp:", 5)) c = p;   // a plaintext NSP is read as a NUP file (nsp_toc.h)
    size_t L = strlen(spec);
    if (!c) {
        if (L < 4 || (strcmp(spec + L - 4, ".nup") && strcmp(spec + L - 4, ".nsp"))) return 0;
        if (L >= fn) return 0;
        memcpy(file, spec, L + 1); if (sn) sel[0] = 0; return 1;
    }
    size_t flen = (size_t)(c - spec) + 4;
    if (flen >= fn || strlen(c + 5) >= sn) return 0;
    memcpy(file, spec, flen); file[flen] = 0;
    strlcpy(sel, c + 5, sn);
    size_t s = strlen(sel);
    while (s && sel[s - 1] == '/') sel[--s] = 0;
    if (s >= 6 && !strcmp(sel + s - 6, "/romfs")) sel[s - 6] = 0;
    return 1;
}
static int nup_is_spec(const char *spec) { char file[1100], sel[128]; return spec && nup_split(spec, file, sizeof file, sel, sizeof sel); }

// A .nup's file part may be "fd:<n>/<name>" in place of a path: descriptor n, which the launcher opened for a .nup picked with Android's file picker (an app may open
// such a document only through its provider, by no path; android/NUP.md "A .nup used where it is"). <name> is only for messages. Each image opens its own duplicate
// (reads are pread only, so the shared file position never matters) and closes it with the image; the launcher's descriptor stays open for the process's life.
// 1 and *fd for that form, 0 for a path; -1 (errno EBADF) for the form with a descriptor that is not open
static int nup_fd_spec(const char *file, int *fd) {
    if (strncmp(file, "fd:", 3) || file[3] < '0' || file[3] > '9') return 0;
    char *end; long n = strtol(file + 3, &end, 10);
    if ((*end != '/' && *end) || n < 0 || n > INT_MAX) return 0;
    if (fcntl((int)n, F_GETFD) < 0) { errno = EBADF; return -1; }
    *fd = (int)n; return 1;
}
// A read descriptor of the .nup a spec's file part names (its path, or a duplicate of fd:<n>); -1 with errno
static int nup_open_file(const char *file) {
    int fd = -1, k = nup_fd_spec(file, &fd);
    if (k < 0) return -1;
    if (k) return fcntl(fd, F_DUPFD_CLOEXEC, 0);
    return open(file, O_RDONLY | O_CLOEXEC);
}


// A paired NUP can label both records with the same application ID. Resolve the two programs before selecting a RomFS.
typedef struct {
    const uint8_t *dirs, *files, *kids, *pool;
    uint64_t nd, nf, nkids, pool_size, blob, fsize;
} nup_tables;

static uint32_t nup_child(const nup_tables *t, uint32_t dir, const char *name) {
    if (dir >= t->nd) return NUP_NONE;
    const uint8_t *d = t->dirs + 0x18ull * dir;
    uint64_t lo = nup_u32(d + 8), hi = lo + nup_u32(d + 12);
    if (hi > t->nkids) return NUP_NONE;
    size_t len = strlen(name);
    while (lo < hi) {
        uint64_t mid = (lo + hi) / 2;
        uint32_t id = nup_u32(t->kids + 4 * mid);
        if (id >= t->nd + t->nf) return NUP_NONE;
        const uint8_t *r = id < t->nd ? t->dirs + 0x18ull * id : t->files + 0x50ull * (id - t->nd);
        uint64_t off = nup_u32(r), n = nup_u32(r + 4);
        if (off + n > t->pool_size) return NUP_NONE;
        int cmp = memcmp(t->pool + off, name, n < len ? n : len);
        if (!cmp && n == len) return id;
        if (cmp < 0 || (!cmp && n < len)) lo = mid + 1;
        else hi = mid;
    }
    return NUP_NONE;
}

static uint64_t nup_program_id(const nup_tables *t, int fd, uint32_t exe) {
    uint32_t main = nup_child(t, exe, "main"), meta = nup_child(t, exe, "main.npdm");
    if (main < t->nd || main == NUP_NONE || meta < t->nd || meta == NUP_NONE) return 0;
    if (!nup_u64(t->files + 0x50 * (main - t->nd) + 8)) return 0;
    const uint8_t *r = t->files + 0x50 * (meta - t->nd);
    uint64_t size = nup_u64(r + 8), off = nup_u64(r + 0x10), stored = nup_u64(r + 0x18);
    uint8_t codec = r[0x40];
    if (size < 0x80 || size > (4u << 20) || !stored || stored > (4u << 20) || off < t->blob || off % 16 ||
            off > t->fsize || stored > t->fsize - off || codec > 2 || (!codec && size != stored)) return 0;
    uint64_t pid = 0;
    uint8_t *data = malloc(size + (codec ? stored : 0)), hash[32];
    if (!data) return 0;
    if (codec == 2) { char why[160]; if (nup_lz4b(fd, off, stored, size, data, -1, why, sizeof why)) goto done; }
    else if (!romfs_image_read(fd, data + (codec ? size : 0), stored, (off_t)off)) goto done;
    if (codec == 1) {
#ifdef DM_NUP_ZSTD
        if (ZSTD_decompress(data, size, data + size, stored) != size) goto done;
#else
        goto done;
#endif
    }
    plat_sha256(data, size, hash);
    if (!memcmp(hash, r + 0x20, 32) && !memcmp(data, "META", 4)) {
        uint64_t aci = nup_u32(data + 0x70), len = nup_u32(data + 0x74);
        if (aci >= 0x80 && len >= 0x18 && aci + len <= size && !memcmp(data + aci, "ACI0", 4))
            pid = nup_u64(data + aci + 0x10);
    }
done:
    free(data);
    return pid;
}

// Normalize only the private TOC copy, keeping every selector tied to its own physical package.
static int nup_resolve_base(const nup_tables *t, int fd, uint8_t *p) {
    uint32_t exe = nup_u32(p + 0xc);
    uint64_t label = nup_u64(p), pid = nup_program_id(t, fd, exe);
    if (!pid || (label && ((label ^ pid) & 0x00fffffffffffffeull))) return 0;
    memcpy(p, &pid, 8);
    if (nup_u32(p + 0x10) == NUP_NONE) {
        uint32_t programs = nup_child(t, nup_u32(p + 8), "program");
        uint32_t root = nup_child(t, programs, pid & 1 ? "1" : "0");
        uint32_t rom = nup_child(t, root, "romfs");
        if (rom < t->nd && nup_child(t, root, "exefs") == exe) memcpy(p + 0x10, &rom, 4);
    }
    return !(pid & 1) || nup_u32(p + 0x10) < t->nd;
}

// Opens spec as an image; NULL with errno set (EINVAL for a file that is not a valid NUP or a selector naming no package) and a reason in why.
static romfs_img *nup_image_open(const char *spec, char *why, size_t wn) {
    char file[1100], sel[128]; uint8_t sb[0x80]; uint8_t *toc = NULL; romfs_img *m = NULL; nup_aux *aux = NULL; uint32_t *queue = NULL; uint8_t *seen = NULL;
    int fd = -1, e = EINVAL; struct stat st;
#define NUP_BAD(...) do { snprintf(why, wn, __VA_ARGS__); goto bad; } while (0)
    if (!nup_split(spec, file, sizeof file, sel, sizeof sel)) NUP_BAD("not a .nup path");
    if ((fd = nup_open_file(file)) < 0) { e = errno; NUP_BAD("cannot open %s", file); }
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || !romfs_image_read(fd, sb, sizeof sb, 0)) { e = errno ? errno : EINVAL; NUP_BAD("cannot read the superblock (not a file?)"); }
    e = EINVAL;
    int nsp = !memcmp(sb, "PFS0", 4);   // a plaintext NSP: its TOC is made from it, its files are extents of it at any alignment (nsp_toc.h)
    if (!nsp && memcmp(sb, "NUP\x01", 4)) NUP_BAD("not a NUP file (magic)");
    uint16_t hsize; memcpy(&hsize, sb + 4, 2);
    uint64_t toc_off = nup_u64(sb + 8), toc_size = nup_u64(sb + 0x10), blob = nup_u64(sb + 0x38), fsize = nup_u64(sb + 0x40);
    uint32_t npk = nup_u32(sb + 0x48), sflags = nup_u32(sb + 0x4C);
    if (nsp) {
        if (!nsp_toc_build(fd, (uint64_t)st.st_size, &toc, &toc_size, &npk, why, wn)) { e = EINVAL; goto bad; }
        blob = 0; fsize = (uint64_t)st.st_size;
    } else {
    // The other layout (other NUP packers, which also write codec 2, LZ4B): the extents right after the header, the TOC last and ending the file (blob = the
    // file's end; fsize then counts the content, not the file). Extents then lie in [hsize, toc_off)
    if (hsize >= 0x80 && toc_off > hsize && toc_size >= 0x30 && toc_size <= (1ull << 31) && toc_off + toc_size == (uint64_t)st.st_size && blob == (uint64_t)st.st_size) {
        blob = hsize; fsize = toc_off;
    } else
    if (hsize < 0x80 || toc_off != hsize || blob % 16 || toc_size < 0x30 || toc_size > (1ull << 31) || blob < toc_off + toc_size || fsize != (uint64_t)st.st_size)
        NUP_BAD("superblock sizes do not match the file (copied in part?)");
    if (sflags) NUP_BAD("unknown superblock flags %#x", sflags);
    if (!npk) NUP_BAD("no packages");
    if (!(toc = malloc((size_t)toc_size))) { e = ENOMEM; NUP_BAD("out of memory for the TOC"); }
    if (!romfs_image_read(fd, toc, (size_t)toc_size, (off_t)toc_off)) { e = errno ? errno : EINVAL; NUP_BAD("cannot read the TOC"); }
    e = EINVAL;
    { uint8_t h[32]; plat_sha256(toc, (size_t)toc_size, h); if (memcmp(h, sb + 0x18, 32)) NUP_BAD("the TOC's SHA-256 does not match (a damaged file)"); }
    }
    if (memcmp(toc, "TOC\x01", 4) || nup_u32(toc + 4) != npk) NUP_BAD("bad TOC header");
    uint64_t nd = nup_u64(toc + 8), nf = nup_u64(toc + 0x10), pool_off = nup_u64(toc + 0x18), pool_size = nup_u64(toc + 0x20);
    uint64_t o_pk = 0x30, o_dir = o_pk + 0x40ull * npk;
    if (nd > toc_size / 0x18 || nf > toc_size / 0x50 || nd + nf > UINT32_MAX) NUP_BAD("bad TOC counts");
    uint64_t o_file = o_dir + 0x18 * nd, o_kids = o_file + 0x50 * nf;
    if (o_kids > toc_size || pool_off < o_kids || pool_off > toc_size || pool_size > toc_size - pool_off) NUP_BAD("TOC regions out of bounds");
    uint64_t nkids = (pool_off - o_kids) / 4;   // the children array runs up to the string pool (SPEC §3: the pool comes after it)
    const uint8_t *pool = toc + pool_off;

    uint8_t *base[2];
    uint32_t bases = 0;
    for (uint32_t i = 0; i < npk; i++) {
        uint8_t *p = toc + o_pk + 0x40ull * i;
        if (p[0x18] != 0) continue;
        if (bases == 2) NUP_BAD("more than two base packages");
        base[bases++] = p;
    }
    uint64_t app = 0, edition = 0;
    if (bases == 2) {
        nup_tables t = {toc + o_dir, toc + o_file, toc + o_kids, pool, nd, nf, nkids, pool_size, blob, fsize};
        for (int i = 0; i < 2; i++) {
            if (!nup_resolve_base(&t, fd, base[i])) NUP_BAD("invalid program or missing data in paired base %d", i + 1);
            uint64_t pid = nup_u64(base[i]);
            if ((pid >> 48) == 0x0100 && !(pid & 0xfff)) app = pid;
            if ((pid >> 48) == 0x0400 && (pid & 0xfff) == 1) edition = pid;
        }
        if (!app || edition != (0x0400000000000001ull | (app & 0x00ffffffffffffffull))) NUP_BAD("ambiguous base packages");
    }
    int program1 = !strcmp(sel, "program/1");
    if (program1 && bases != 2) NUP_BAD("no program 1");
    int64_t pick = -1; uint32_t best_ver = 0; int want_kind = -1; uint64_t want_tid = 0; uint32_t want_ver = 0; int aoc = -1;
    if (!sel[0]) want_kind = -2;   // the highest-version update, else the base
    else if (!strcmp(sel, "base") || program1) want_kind = 0;
    else if (!strncmp(sel, "update/", 7) && sel[7] && strspn(sel + 7, "0123456789") == strlen(sel + 7)) { want_kind = 1; want_ver = (uint32_t)strtoul(sel + 7, NULL, 10); }
    else if (!strncmp(sel, "addon/", 6) && strlen(sel + 6) == 16 && strspn(sel + 6, "0123456789abcdefABCDEF") == 16) { want_kind = 2; want_tid = strtoull(sel + 6, NULL, 16); }
    else if (!strncmp(sel, "aoc/", 4) && sel[4] && strspn(sel + 4, "0123456789") == strlen(sel + 4)) { want_kind = 2; aoc = atoi(sel + 4); }
    else NUP_BAD("unknown selector \"%s\" (base, program/1, update/<version> or addon/<title ID>)", sel);
    for (uint32_t i = 0; i < npk; i++) {
        const uint8_t *p = toc + o_pk + 0x40ull * i; uint8_t kind = p[0x18];
        if (kind >= 5) NUP_BAD("package %u: unknown kind %u", i, kind);
        uint64_t tid = nup_u64(p); uint32_t ver = nup_u32(p + 0x14);
        if (bases == 2 && kind == 0 && tid != (program1 ? edition : app)) continue;
        if (bases == 2 && kind == 1 && tid != app && tid != (app | 0x800)) NUP_BAD("update does not belong to the Switch base");
        if (nup_u32(p + 0x10) == NUP_NONE || (pick >= 0 && want_kind != -2)) continue;
        if (want_kind == -2) { if (kind == 1 && (pick < 0 || toc[o_pk + 0x40 * pick + 0x18] != 1 || ver > best_ver)) { pick = i; best_ver = ver; }
                               else if (kind == 0 && pick < 0) pick = i; }
        else if (kind == want_kind && (want_kind == 0 || (want_kind == 1 && ver == want_ver) || (want_kind == 2 && (aoc >= 0 ? (int)(tid & 0xfff) == aoc : tid == want_tid)))) { pick = i; if (bases != 2) break; }
    }
    if (pick < 0) NUP_BAD("no package %s with a RomFS", sel[0] ? sel : "(update or base)");
    uint32_t root = nup_u32(toc + o_pk + 0x40 * pick + 0x10);
    if (root >= nd) NUP_BAD("package romfs_dir out of range");

    // Breadth-first walk from the RomFS root: entry 0 is the root, each directory's children are one run of entries (romfs_image_open's shape)
    uint64_t n = 1, names = 0, nz = 0;
    if (!(queue = malloc(sizeof *queue * (size_t)(nd + 1))) || !(seen = calloc((size_t)nd, 1))) { e = ENOMEM; NUP_BAD("out of memory"); }
    // pass 1: count entries, name bytes and compressed files, and check the tree
    { uint64_t qh = 0, qt = 0; queue[qt++] = root; seen[root] = 1;
      while (qh < qt) {
          const uint8_t *d = toc + o_dir + 0x18ull * queue[qh++];
          uint64_t first = nup_u32(d + 8), cnt = nup_u32(d + 12);
          if (first > nkids || cnt > nkids - first) NUP_BAD("a directory's children are out of range");
          const uint8_t *prev = NULL; uint32_t plen = 0;
          for (uint64_t j = 0; j < cnt; j++) {
              uint32_t id = nup_u32(toc + o_kids + 4 * (first + j));
              if (id >= nd + nf) NUP_BAD("a child node id is out of range");
              const uint8_t *r = id < nd ? toc + o_dir + 0x18ull * id : toc + o_file + 0x50ull * (id - nd);
              uint32_t no = nup_u32(r), nl = nup_u32(r + 4);
              if ((uint64_t)no + nl > pool_size || !nl || nl > 0x300) NUP_BAD("a name is out of range");
              const uint8_t *nm = pool + no;
              if (memchr(nm, 0, nl) || memchr(nm, '/', nl) || (nl == 1 && nm[0] == '.') || (nl == 2 && !memcmp(nm, "..", 2))) NUP_BAD("a name is not a plain file name");
              if (prev) { int c = memcmp(prev, nm, plen < nl ? plen : nl); if (c > 0 || (!c && plen >= nl)) NUP_BAD("children are not sorted by name (or repeat a name)"); }
              prev = nm; plen = nl;
              if (id < nd) { if (seen[id]) NUP_BAD("a directory is reached twice"); seen[id] = 1; queue[qt++] = id; }
              else {
                  uint64_t size = nup_u64(r + 8), xo = nup_u64(r + 0x10), xs = nup_u64(r + 0x18); uint8_t codec = r[0x40];
                  if (codec > 2) NUP_BAD("unknown codec %u", codec);
                  if (size && (xo < blob || (xo % 16 && !nsp) || xs > fsize - xo || xo > fsize)) NUP_BAD("a file's extent is out of bounds");
                  if (!codec && xs != size) NUP_BAD("a raw file's extent is not its size");
                  if (codec && size) { if (!xs) NUP_BAD("an empty compressed extent"); nz++; }
              }
              n++; names += nl;
          }
      }
    }
    if (n > UINT32_MAX) NUP_BAD("too many entries");
    // pass 2: the entries, in the same order
    size_t isz = (size_t)n * sizeof(img_ent) + (size_t)names;
    if (!(m = calloc(1, sizeof *m))) { e = ENOMEM; NUP_BAD("out of memory"); }
    m->fd = fd; fd = -1;
    if (!(m->e = malloc(isz ? isz : 1)) || !(aux = calloc(1, sizeof *aux))) { e = ENOMEM; NUP_BAD("out of memory"); }
    pthread_mutex_init(&aux->lock, NULL); pthread_cond_init(&aux->cv, NULL); pthread_mutex_init(&aux->blk_lock, NULL); pthread_cond_init(&aux->blk_cv, NULL);
    if (nz && !(aux->z = calloc((size_t)nz, sizeof *aux->z))) { e = ENOMEM; NUP_BAD("out of memory"); }
    m->n = n; m->names = (const char *)m->e + n * sizeof(img_ent); aux->nz = nz;
    { const char *mb = getenv("DM_NUP_CACHE_MB"); aux->budget = (uint64_t)(mb && *mb ? atoll(mb) : 128) << 20; }
    { const char *mb = getenv("DM_NUP_DISK_MB"); aux->disk_min = (uint64_t)((mb && *mb ? strtod(mb, NULL) : 64) * 1048576.0); }   // (a fraction of a MiB: the unit test)
    { const char *kb = getenv("DM_NUP_BLOCK_KB"); aux->block_min = (uint64_t)(kb && *kb ? atoll(kb) : 1024) << 10; }
    { const char *b = strrchr(file, '/'); snprintf(aux->what, sizeof aux->what, "%s package %s", b ? b + 1 : file, sel[0] ? sel : "(newest)"); }
    m->aux = aux; m->aux_free = nup_aux_free;
    { char *np = (char *)m->names; uint64_t at = 0, k = 1, zi = 0, qh = 0, qt = 0;
      memset(&m->e[0], 0, sizeof m->e[0]); queue[qt++] = root;
      // entry k of a directory is dequeued in entry order: the queue holds NUP dir ids and, in step, the image entries they became (entry 0, then each directory child in turn)
      uint64_t *ent_of = malloc(sizeof *ent_of * (size_t)(nd + 1)); if (!ent_of) { e = ENOMEM; NUP_BAD("out of memory"); }
      ent_of[0] = 0;
      while (qh < qt) {
          uint64_t me = ent_of[qh]; const uint8_t *d = toc + o_dir + 0x18ull * queue[qh++];
          uint64_t first = nup_u32(d + 8), cnt = nup_u32(d + 12);
          m->e[me].a = k; m->e[me].b = cnt;
          for (uint64_t j = 0; j < cnt; j++, k++) {
              uint32_t id = nup_u32(toc + o_kids + 4 * (first + j));
              const uint8_t *r = id < nd ? toc + o_dir + 0x18ull * id : toc + o_file + 0x50ull * (id - nd);
              uint32_t no = nup_u32(r), nl = nup_u32(r + 4);
              img_ent *x = &m->e[k]; memset(x, 0, sizeof *x);
              x->name = (uint32_t)at; x->nlen = (uint16_t)nl; memcpy(np + at, pool + no, nl); at += nl;
              if (id < nd) { ent_of[qt] = k; queue[qt++] = id; }
              else {
                  x->type = 1; x->b = nup_u64(r + 8);
                  if (r[0x40] && x->b) { nup_z *z = &aux->z[zi]; z->off = nup_u64(r + 0x10); z->stored = nup_u64(r + 0x18); z->size = x->b; z->codec = r[0x40]; x->a = zi++; x->flags = IMG_ENT_ZSTD; }
                  else x->a = nup_u64(r + 0x10);
              }
          }
      }
      free(ent_of);
    }
    free(queue); free(seen); free(toc);
    return m;
bad:
    if (m) { m->aux = NULL; romfs_image_close(m); m = NULL; } else if (fd >= 0) close(fd);
    nup_aux_free(aux); free(queue); free(seen); free(toc);
    errno = e; return NULL;
#undef NUP_BAD
}

// Frees cached buffers no open holds, oldest first, until the cache fits its budget (or only held ones are left). Called with a->lock held
static void nup_z_trim(nup_aux *a) {
    while (a->held > a->budget) {
        nup_z *old = NULL;
        for (uint64_t i = 0; i < a->nz; i++) { nup_z *z = &a->z[i]; if (z->buf && !z->mapped && !z->refs && !z->loading && (!old || z->used < old->used)) old = z; }
        if (!old) return;
        free(old->buf); old->buf = NULL; a->held -= old->size;
    }
}
#ifdef DM_NUP_ZSTD
// A large file: its frame decompressed by streaming (8 MiB at a time) into an unlinked temporary file, mapped read-only. NULL when there is no
// temporary file (the caller falls back to memory) or the frame is bad (*bad set, the reason in why)
static uint8_t *nup_z_disk(int fd, const nup_z *z, int *bad, char *why, size_t wn) {
    const char *td = getenv("TMPDIR"); char path[512];
    snprintf(path, sizeof path, "%s/nup-XXXXXX", td && *td ? td : "/tmp");
    int t = mkstemp(path); if (t < 0) { LOG("[RED] fs NUP: no temporary file in %s (errno %d): a %llu MiB compressed file is decompressed into memory", td && *td ? td : "/tmp", errno, (unsigned long long)(z->size >> 20)); return NULL; }
    unlink(path);
    enum { CH = 8 << 20 };
    uint8_t *in = malloc(CH), *outb = malloc(CH); ZSTD_DStream *ds = ZSTD_createDStream(); uint64_t done = 0, rd = 0; int e = 0; size_t last = 0;
    if (!in || !outb || !ds) e = ENOMEM;
    while (!e && rd < z->stored) {
        size_t n = z->stored - rd < CH ? (size_t)(z->stored - rd) : CH;
        if (!romfs_image_read(fd, in, n, (off_t)(z->off + rd))) { e = errno ? errno : EIO; snprintf(why, wn, "cannot read the extent (errno %d)", e); *bad = 1; break; }
        rd += n;
        ZSTD_inBuffer ib = {in, n, 0};
        // Until this chunk is consumed, and at the extent's end until the decoder has given out all it holds (a full output buffer may leave decoded bytes inside it)
        for (int more = 1; !e && more;) {
            ZSTD_outBuffer ob = {outb, CH, 0};
            size_t r = ZSTD_decompressStream(ds, &ob, &ib); last = r;
            if (ZSTD_isError(r)) { LOG("[RED] fs NUP: streaming zstd refused a %llu MiB file (%s): decompressed into memory", (unsigned long long)(z->size >> 20), ZSTD_getErrorName(r)); e = EIO; break; }   // (e.g. a frame window beyond the streaming limit: the one-shot decoder has none)
            more = ib.pos < ib.size || (rd == z->stored && r != 0 && ob.pos == ob.size);
            if (done + ob.pos > z->size) { snprintf(why, wn, "zstd: the frame is longer than the file's %llu bytes", (unsigned long long)z->size); e = EIO; *bad = 1; break; }
            for (size_t w = 0; w < ob.pos;) { ssize_t k = pwrite(t, outb + w, ob.pos - w, (off_t)(done + w)); if (k <= 0) { e = errno ? errno : EIO; break; } w += (size_t)k; }
            done += ob.pos;
        }
    }
    if (!e && done != z->size) { snprintf(why, wn, "zstd: short frame (%llu of %llu bytes; %llu of %llu stored bytes read, the decoder %s)", (unsigned long long)done, (unsigned long long)z->size, (unsigned long long)rd, (unsigned long long)z->stored, last ? "still wanted input: the extent is cut short" : "ended its frame there"); e = EIO; *bad = 1; }
    free(in); free(outb); if (ds) ZSTD_freeDStream(ds);
    void *p = MAP_FAILED;
    if (!e) p = mmap(NULL, z->size ? (size_t)z->size : 1, PROT_READ, MAP_SHARED, t, 0);
    close(t);   // (the map keeps the file; unlinked, it goes with the map)
    if (p == MAP_FAILED) { if (!*bad && e != EIO) LOG("[RED] fs NUP: no temporary file for a %llu MiB compressed file in %s (errno %d): decompressed into memory", (unsigned long long)(z->size >> 20), td && *td ? td : "/tmp", e ? e : errno); return NULL; }
    return p;
}
#endif
// The decompressed bytes of compressed file zi, held for the caller (one reference: nup_z_put gives it back). NULL with errno set on failure, the
// reason in why. A file being decompressed by another thread is waited for, not decompressed twice
static const uint8_t *nup_z_get(romfs_img *m, uint64_t zi, char *why, size_t wn) {
    nup_aux *a = m->aux; nup_z *z = &a->z[zi];
    pthread_mutex_lock(&a->lock);
    while (z->loading) pthread_cond_wait(&a->cv, &a->lock);
    if (z->buf) { z->refs++; z->used = ++a->clock; pthread_mutex_unlock(&a->lock); return z->buf; }
    z->loading = 1; pthread_mutex_unlock(&a->lock);
    uint8_t *out = NULL, *src = NULL; int e = 0;
#ifndef DM_NUP_ZSTD
    snprintf(why, wn, "this host is built without a zstd decompressor (DM_NUP_ZSTD)"); e = ENOTSUP;
#else
    int bad = 0; uint8_t mapped = 0;
    if (z->codec == 2) {   // LZ4B: a large file into an unlinked temporary file mapped read-only, like a zstd one (nup_z_disk), else into memory
        if (a->disk_min && z->size >= a->disk_min) {
            const char *td = getenv("TMPDIR"); char path[512];
            snprintf(path, sizeof path, "%s/nup-XXXXXX", td && *td ? td : "/tmp");
            int t = mkstemp(path);
            if (t >= 0) {
                unlink(path);
                if ((e = nup_lz4b(m->fd, z->off, z->stored, z->size, NULL, t, why, wn))) bad = 1;
                else {
                    void *p = mmap(NULL, z->size ? (size_t)z->size : 1, PROT_READ, MAP_SHARED, t, 0);
                    if (p != MAP_FAILED) { out = p; mapped = 1; LOGQ(fs, "fs NUP: a %.0f MiB LZ4B file of %s decompressed into a temporary file, mapped read-only", z->size / 1048576.0, a->what); }
                }
                close(t);
            }
        }
        if (mapped || bad) {}
        else if (!(out = malloc(z->size ? (size_t)z->size : 1))) { snprintf(why, wn, "out of memory for %llu bytes", (unsigned long long)z->size); e = ENOMEM; }
        else e = nup_lz4b(m->fd, z->off, z->stored, z->size, out, -1, why, wn);
    } else {
    if (a->disk_min && z->size >= a->disk_min) {
        uint64_t t0 = dm_now_ns_nup();
        if ((out = nup_z_disk(m->fd, z, &bad, why, wn))) { mapped = 1; LOGQ(fs, "fs NUP: a %.0f MiB compressed file of %s decompressed into a temporary file (%.1f s), mapped read-only", z->size / 1048576.0, a->what, (dm_now_ns_nup() - t0) / 1e9); }
        else if (bad) e = EIO;
    }
    if (mapped || e) {}
    else if (!(out = malloc(z->size ? (size_t)z->size : 1)) || !(src = malloc((size_t)z->stored))) { snprintf(why, wn, "out of memory for %llu bytes", (unsigned long long)z->size); e = ENOMEM; }
    else if (!romfs_image_read(m->fd, src, (size_t)z->stored, (off_t)z->off)) { e = errno ? errno : EIO; snprintf(why, wn, "cannot read the extent (errno %d)", e); }
    else {
        size_t r = ZSTD_decompress(out, (size_t)z->size, src, (size_t)z->stored);
        if (ZSTD_isError(r) || r != z->size) {
            // The decoder's error strings are stripped (dm/third_party/zstd), so name what the extent holds: a package copy that has zeros where a file was (a
            // cut or sparse copy) or other wrong bytes shows in the extent's start, and says the file must be copied again, not that the reader is wrong
            size_t nz4 = z->stored < 4096 ? (size_t)z->stored : 4096, nzero = 0; while (nzero < nz4 && !src[nzero]) nzero++;
            snprintf(why, wn, "zstd: %s (%zu of %llu bytes decoded); the stored extent (%llu bytes at 0x%llx of the .nup) begins %02x %02x %02x %02x%s",
                     ZSTD_isError(r) ? "the frame does not decode" : "short frame", ZSTD_isError(r) ? 0 : r, (unsigned long long)z->size, (unsigned long long)z->stored, (unsigned long long)z->off,
                     src[0], z->stored > 1 ? src[1] : 0, z->stored > 2 ? src[2] : 0, z->stored > 3 ? src[3] : 0,
                     nzero == nz4 ? " and is all zeros there: the package file is damaged or was copied incompletely; copy it again and check it against its hashes" : "");
            e = EIO;
        }
    }
    }   // (codec 1)
#endif
    free(src);
    pthread_mutex_lock(&a->lock);
    z->loading = 0;
#ifdef DM_NUP_ZSTD
    if (e) { if (!mapped) free(out); out = NULL; }
    else {
        z->buf = out; z->mapped = mapped; z->refs++; z->used = ++a->clock; a->ndec++; if (!mapped) a->held += z->size; nup_z_trim(a);
        if (!(a->ndec & 255)) LOGQ(fs, "fs NUP: %llu decompressions of the %llu compressed files of %s so far (a file the cache gave up is decompressed again at its next open)", (unsigned long long)a->ndec, (unsigned long long)a->nz, a->what);
    }
#else
    if (e) { free(out); out = NULL; }
    else { z->buf = out; z->refs++; z->used = ++a->clock; a->held += z->size; nup_z_trim(a); }
#endif
    pthread_cond_broadcast(&a->cv); pthread_mutex_unlock(&a->lock);
    if (e) errno = e;
    return out;
}
static void nup_z_put(romfs_img *m, uint64_t zi) {
    nup_aux *a = m->aux; pthread_mutex_lock(&a->lock);
    if (a->z[zi].refs) a->z[zi].refs--;
    nup_z_trim(a); pthread_mutex_unlock(&a->lock);
}

// ---- An LZ4B file read in place ----
// LZ4B blocks are independent, so a large file (aux->block_min, DM_NUP_BLOCK_KB, default 1 MiB and more) is never decompressed whole: its open reads the block table and
// a read decodes the blocks it touches. The Witcher 3's Switch 2 package keeps 63.5 GiB this way (texture.cache 21.9 GiB, buffers.bundle 18.4 GiB), all opened at
// boot: decompressed whole at open, that is minutes of loading screen and that much storage for the temporary files.
// The last decoded blocks are kept (NUP_BLK_CACHE bytes in all), as a game reads a file's headers in small pieces.
#define NUP_BLK_CACHE (8u << 20)
// The block table of file zi, read once and checked whole. Called by the one thread that has z->loading. 0, or an errno with why set
static int nup_blk_table(int fd, nup_z *z, char *why, size_t wn) {
    uint8_t h[16];
    if (z->stored < 16 || !romfs_image_read(fd, h, 16, (off_t)z->off)) { snprintf(why, wn, "LZ4B: cannot read the extent's header"); return EIO; }
    uint32_t lg = nup_u32(h + 4); uint64_t nb = nup_u64(h + 8);
    if (memcmp(h, "LZ4B", 4) || lg < 10 || lg > 24) { snprintf(why, wn, "LZ4B: the extent at 0x%llx is not an LZ4B container", (unsigned long long)z->off); return EIO; }
    uint64_t bs = 1ull << lg;
    if (nb != (z->size + bs - 1) / bs || nb > (z->stored - 16) / 8 || 16 + 8 * (nb + 1) > z->stored) { snprintf(why, wn, "LZ4B: %llu blocks for %llu bytes", (unsigned long long)nb, (unsigned long long)z->size); return EIO; }
    uint64_t *t = malloc((size_t)(8 * (nb + 1)));
    if (!t) { snprintf(why, wn, "LZ4B: out of memory for the block table"); return ENOMEM; }
    if (!romfs_image_read(fd, t, (size_t)(8 * (nb + 1)), (off_t)(z->off + 16))) { free(t); snprintf(why, wn, "LZ4B: cannot read the block table"); return EIO; }
    for (uint64_t k = 0; k < nb; k++) if (t[k + 1] < t[k] || t[k + 1] > z->stored || t[k + 1] - t[k] > bs * 2 + 64) {
        free(t); snprintf(why, wn, "LZ4B: block %llu is outside its extent", (unsigned long long)k); return EIO; }
    z->lg = (uint8_t)lg; z->tab = t;
    return 0;
}
// Block k of file z into dst (a block's length); *cb is the caller's buffer for compressed bytes, made when first needed. 0, or an errno with why set
static int nup_blk_decode(int fd, const nup_z *z, uint64_t k, uint8_t *dst, uint8_t **cb, char *why, size_t wn) {
    uint64_t bs = 1ull << z->lg, a = z->tab[k], n = z->tab[k + 1] - a, want = z->size - k * bs < bs ? z->size - k * bs : bs;
    uint8_t *to = dst;
    if (n != want) {
        if (!*cb && !(*cb = malloc((size_t)bs * 2 + 64))) { snprintf(why, wn, "LZ4B: out of memory"); return ENOMEM; }
        to = *cb;
    }
    if (!romfs_image_read(fd, to, (size_t)n, (off_t)(z->off + a))) { snprintf(why, wn, "LZ4B: cannot read block %llu", (unsigned long long)k); return EIO; }
    if (n != want && nup_lz4_block(to, (size_t)n, dst, (size_t)want) != want) { snprintf(why, wn, "LZ4B: block %llu does not decode to %llu bytes", (unsigned long long)k, (unsigned long long)want); return EIO; }
    return 0;
}
// len bytes at off of file zi, whose table is read. A thread holds at most one cached block at a time, and only while it decodes or copies it
static int nup_blk_read(romfs_img *m, uint64_t zi, uint64_t off, uint8_t *buf, size_t len, char *why, size_t wn) {
    nup_aux *a = m->aux; const nup_z *z = &a->z[zi]; uint64_t bs = 1ull << z->lg; uint8_t *cb = NULL; int e = 0;
    while (len && !e) {
        uint64_t k = off >> z->lg; size_t in = (size_t)(off & (bs - 1)), n = (size_t)bs - in; if (n > len) n = len;
        nup_blk *s = NULL; int made = 0;
        pthread_mutex_lock(&a->blk_lock);
        for (;;) {
            nup_blk *old = NULL; s = NULL;
            uint32_t lim = NUP_BLK_CACHE >> z->lg; if (lim > NUP_BLKS) lim = NUP_BLKS; if (lim < 4) lim = 4;
            for (uint32_t i = 0; i < NUP_BLKS; i++) {
                nup_blk *c = &a->blk[i];
                if (c->valid && c->zi == zi && c->k == k) { s = c; break; }
                if (i < lim && !c->pins && (!old || c->used < old->used)) old = c;
            }
            if (s) { if (!s->loading) break; pthread_cond_wait(&a->blk_cv, &a->blk_lock); continue; }   // (another thread decodes it: look again when it is done)
            if (old) { s = old; made = 1; break; }
            pthread_cond_wait(&a->blk_cv, &a->blk_lock);
        }
        s->pins++; s->used = ++a->blk_clock;
        if (made) { s->valid = 1; s->loading = 1; s->zi = zi; s->k = k; }
        pthread_mutex_unlock(&a->blk_lock);
        if (made) {
            if (s->cap < bs) { free(s->buf); s->buf = malloc((size_t)bs); s->cap = s->buf ? (size_t)bs : 0; }
            if (!s->buf) { snprintf(why, wn, "LZ4B: out of memory for a block"); e = ENOMEM; }
            else e = nup_blk_decode(m->fd, z, k, s->buf, &cb, why, wn);
            if (!e) memcpy(buf, s->buf + in, n);
        } else memcpy(buf, s->buf + in, n);
        pthread_mutex_lock(&a->blk_lock);
        if (made) { s->loading = 0; if (e) s->valid = 0; }
        s->pins--; pthread_cond_broadcast(&a->blk_cv);
        pthread_mutex_unlock(&a->blk_lock);
        buf += n; off += n; len -= n;
    }
    free(cb);
    if (e) errno = e;
    return !e;
}
static int nup_z_inplace(const nup_aux *a, const nup_z *z) { return z->codec == 2 && a->block_min && z->size >= a->block_min; }
// A compressed file's open, its reads and its close: a large LZ4B file by blocks (nothing held), any other one decompressed whole and held while it is open
// (nup_z_get). 1, or 0 with errno and why set. nup_z_read works without an open too
static int nup_z_open(romfs_img *m, uint64_t zi, char *why, size_t wn) {
    nup_aux *a = m->aux; nup_z *z = &a->z[zi];
    if (!nup_z_inplace(a, z)) return nup_z_get(m, zi, why, wn) != NULL;
    pthread_mutex_lock(&a->lock);
    while (z->loading) pthread_cond_wait(&a->cv, &a->lock);
    if (z->tab) { pthread_mutex_unlock(&a->lock); return 1; }
    z->loading = 1; pthread_mutex_unlock(&a->lock);
    nup_z t = *z; int e = nup_blk_table(m->fd, &t, why, wn);
    pthread_mutex_lock(&a->lock);
    if (!e) { z->lg = t.lg; z->tab = t.tab; }
    z->loading = 0; pthread_cond_broadcast(&a->cv); pthread_mutex_unlock(&a->lock);
    if (e) errno = e;
    return !e;
}
static int nup_z_read(romfs_img *m, uint64_t zi, uint64_t off, void *buf, size_t len, char *why, size_t wn) {
    nup_aux *a = m->aux; nup_z *z = &a->z[zi];
    if (off > z->size || len > z->size - off) { snprintf(why, wn, "a read past the file's end"); errno = EINVAL; return 0; }
    if (nup_z_inplace(a, z)) return nup_z_open(m, zi, why, wn) && nup_blk_read(m, zi, off, buf, len, why, wn);
    const uint8_t *p = nup_z_get(m, zi, why, wn); if (!p) return 0;
    memcpy(buf, p + off, len); nup_z_put(m, zi);
    return 1;
}
static void nup_z_close(romfs_img *m, uint64_t zi) { nup_aux *a = m->aux; if (!nup_z_inplace(a, &a->z[zi])) nup_z_put(m, zi); }
