// The Vulkan shader library reader (vka_shlib.h). Every offset in the file is checked once at open, so lookups afterwards index the tables without further checks
#include "vka_shlib.h"
#include <stdatomic.h>
#include <pthread.h>
#ifdef NX_PROFILE_EDITS
#include "plat/plat.h"
#include "../../host/dm.h"   // LOG_ON (log groups)
#include "vka_profile_edits.h"
extern const uint8_t nx_shader_edits[], nx_shader_edits_end[];
extern const uint8_t nx_shader_edits_optional[], nx_shader_edits_optional_end[];
#endif
#include "vka_abi_compat.h"
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// zstd's decompressor (dm/third_party/zstd/zstddeclib.c, linked beside this file): the two calls used
size_t ZSTD_decompress(void *dst, size_t dst_cap, const void *src, size_t src_size);
unsigned ZSTD_isError(size_t code);
const char *ZSTD_getErrorName(size_t code);

static int fail(char *err, size_t n, const char *fmt, ...) {
    if (err && n) { va_list ap; va_start(ap, fmt); vsnprintf(err, n, fmt, ap); va_end(ap); }
    return 0;
}
void vka_shlib_str(const char field[16], char out[17]) { memcpy(out, field, 16); out[16] = 0; }
static int str_is(const char field[16], const char *want) { char s[17]; vka_shlib_str(field, s); return !strcmp(s, want); }

int vka_shlib_check(vka_shlib *L, const void *base, size_t size, const char *chain, const char *vk_chain, const char *game, const char *abi, char *err, size_t errn) {
    memset(L, 0, sizeof *L);
    if (!base || size < sizeof(dmsh_vk_header)) return fail(err, errn, "%zu bytes: shorter than the header", size);
    const dmsh_vk_header *h = base; char s[17];
    if (h->magic != DMSH_VK_LIB_MAGIC) return fail(err, errn, "magic %#x, not a Vulkan shader library", h->magic);
    if (h->version != DMSH_VK_LIB_VERSION) return fail(err, errn, "library format %u, this host reads %u", h->version, DMSH_VK_LIB_VERSION);
    // Another version is taken only by the ABI the header records (12 characters, no NUL; zero in a library made before the field): what this host reads of it is the same
    // or by an older ABI this host plays too (vka_abi_compat.h), when the ABI asked is this host's own: differs says what its modules do otherwise
    int by_abi = 0, compat = -1;
    if ((chain && !str_is(h->chain, chain)) || (vk_chain && !str_is(h->vk_chain, vk_chain))) {
        by_abi = abi && strlen(abi) == sizeof h->abi && !memcmp(h->abi, abi, sizeof h->abi);
        if (!by_abi && abi && !strcmp(abi, DMSH_VK_ABI) && (compat = vka_abi_compat_of(h->abi)) >= 0) by_abi = 2;
        char a[13]; memcpy(a, h->abi, 12); a[12] = 0; for (int i = 0; i < 12; i++) if (a[i] < 32 || a[i] > 126) { a[0] = 0; break; }
        if (!by_abi && chain && !str_is(h->chain, chain)) { vka_shlib_str(h->chain, s); return fail(err, errn, "translator chain %s, this host has %s (library ABI %s, this host's %s)", s, chain, *a ? a : "none", abi ? abi : "not asked"); }
        if (!by_abi) { vka_shlib_str(h->vk_chain, s); return fail(err, errn, "Vulkan chain %s, this host has %s (library ABI %s, this host's %s)", s, vk_chain, *a ? a : "none", abi ? abi : "not asked"); }
    }
    if (game && !str_is(h->game, game)) { vka_shlib_str(h->game, s); return fail(err, errn, "built for game %s, this is %s", s, game); }
    uint64_t sz = size;
    if ((uint64_t)h->entry_off + (uint64_t)h->entry_count * sizeof(dmsh_vk_entry) > sz || (h->entry_off & 7)) return fail(err, errn, "entry table out of the file");
    if ((uint64_t)h->bind_off + (uint64_t)h->bind_count * sizeof(dmsh_vk_bind) > sz || (h->bind_off & 7)) return fail(err, errn, "binding table out of the file");
    if ((uint64_t)h->mod_off + (uint64_t)h->mod_count * sizeof(dmsh_vk_module) > sz || (h->mod_off & 7)) return fail(err, errn, "module table out of the file");
    if (h->blob_off > sz || h->blob_size > sz - h->blob_off) return fail(err, errn, "blob out of the file");
    const uint8_t *b = base;
    L->base = b; L->size = size; L->h = h; L->by_abi = by_abi; L->differs = compat > 0 ? (unsigned)compat : 0;
    L->ent = (const dmsh_vk_entry *)(b + h->entry_off); L->bind = (const dmsh_vk_bind *)(b + h->bind_off); L->mod = (const dmsh_vk_module *)(b + h->mod_off); L->blob = b + h->blob_off;
    for (uint32_t i = 0; i < h->entry_count; i++) {
        const dmsh_vk_entry *e = &L->ent[i];
        if (i && e->key <= L->ent[i - 1].key) return fail(err, errn, "entry %u (key %016llx) out of order", i, (unsigned long long)e->key);
        if ((uint64_t)e->bind + e->bind_count > h->bind_count) return fail(err, errn, "entry %016llx: bindings past the table", (unsigned long long)e->key);
        if ((uint64_t)e->mod + e->mod_count > h->mod_count || !e->mod_count) return fail(err, errn, "entry %016llx: modules past the table", (unsigned long long)e->key);
        if (vka_shlib_c1_off(e) + e->c1_len > h->blob_size) return fail(err, errn, "entry %016llx: c1 bytes past the blob", (unsigned long long)e->key);
        if (e->stage > DMSH_VK_STAGE_MS) return fail(err, errn, "entry %016llx: stage %u", (unsigned long long)e->key, e->stage);
    }
    for (uint32_t i = 0; i < h->mod_count; i++) {
        const dmsh_vk_module *m = &L->mod[i];
        if (vka_shlib_mod_off(m) + m->stored > h->blob_size) return fail(err, errn, "module %u past the blob", i);
        if (m->codec != DMSH_VK_CODEC_RAW && m->codec != DMSH_VK_CODEC_ZSTD) return fail(err, errn, "module %u: codec %u", i, m->codec);
        if (m->size & 3 || m->size < 20 || (m->codec == DMSH_VK_CODEC_RAW && m->stored != m->size)) return fail(err, errn, "module %u: %u bytes of SPIR-V, %u stored", i, m->size, m->stored);
    }
    return 1;
}

int vka_shlib_open(vka_shlib *L, const char *path, const char *chain, const char *vk_chain, const char *game, const char *abi, char *err, size_t errn) {
    memset(L, 0, sizeof *L);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail(err, errn, "cannot open %s", path);
    struct stat st;
    if (fstat(fd, &st) || st.st_size < (off_t)sizeof(dmsh_vk_header)) { close(fd); return fail(err, errn, "%s: no header", path); }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return fail(err, errn, "%s: mmap failed", path);
    if (!vka_shlib_check(L, p, (size_t)st.st_size, chain, vk_chain, game, abi, err, errn)) { munmap(p, (size_t)st.st_size); return 0; }
    L->mapped = 1;
    L->hash = calloc(L->h->entry_count, sizeof *L->hash);
    return 1;
}
int vka_shlib_empty(vka_shlib *L, dmsh_vk_header *h, const char *chain, const char *vk_chain, const char *game, const char *abi, uint16_t sg, uint16_t sa, char *err, size_t errn) {
    memset(L, 0, sizeof *L); memset(h, 0, sizeof *h);
    const char *from[3] = {chain, vk_chain, game}; char *to[3] = {h->chain, h->vk_chain, h->game};
    for (int i = 0; i < 3; i++) if (from[i]) { size_t n = strlen(from[i]); if (n > 16) return fail(err, errn, "header string %s is longer than 16 characters", from[i]); memcpy(to[i], from[i], n); }
    if (abi) { if (strlen(abi) != sizeof h->abi) return fail(err, errn, "ABI %s is not %zu characters", abi, sizeof h->abi); memcpy(h->abi, abi, sizeof h->abi); }
    h->magic = DMSH_VK_LIB_MAGIC; h->version = DMSH_VK_LIB_VERSION; h->subgroup_size = sg; h->ssbo_align = sa;
    h->blob_off = sizeof *h;   // (entry, binding and module tables: no records, at offset 0; an empty blob after the header)
    return vka_shlib_check(L, h, sizeof *h, chain, vk_chain, game, NULL, err, errn);
}
int vka_shlib_extract(vka_shlib *out, const vka_shlib *L, const dmsh_vk_entry *e, char *err, size_t errn) {
    memset(out, 0, sizeof *out);
    if (!L || !L->h || !e) return fail(err, errn, "no entry");
    // Layout: header, the entry, its bindings, its module records (each table 8-aligned: the records are 64, 24 and 16 bytes), then the blob (16-aligned): c1 bytes, modules
    size_t eo = sizeof(dmsh_vk_header), bo = eo + sizeof(dmsh_vk_entry), mo = bo + (size_t)e->bind_count * sizeof(dmsh_vk_bind), blo = (mo + (size_t)e->mod_count * sizeof(dmsh_vk_module) + 15) & ~(size_t)15;
    uint64_t blob = e->c1_len ? ((uint64_t)e->c1_len + 15) & ~15ull : 0;
    for (unsigned i = 0; i < e->mod_count; i++) blob += ((uint64_t)L->mod[e->mod + i].stored + 15) & ~15ull;
    if (blob > (1ull << 31)) return fail(err, errn, "entry %016llx: %llu blob bytes", (unsigned long long)e->key, (unsigned long long)blob);
    uint8_t *b = calloc(1, blo + (size_t)blob);
    if (!b) return fail(err, errn, "entry %016llx: %zu bytes not allocated", (unsigned long long)e->key, blo + (size_t)blob);
    dmsh_vk_header *h = (dmsh_vk_header *)b; *h = *L->h;
    h->entry_count = 1; h->entry_off = (uint32_t)eo; h->bind_count = e->bind_count; h->bind_off = (uint32_t)bo; h->mod_count = e->mod_count; h->mod_off = (uint32_t)mo;
    h->blob_off = blo; h->blob_size = blob;
    dmsh_vk_entry *ne = (dmsh_vk_entry *)(b + eo); *ne = *e; ne->bind = 0; ne->mod = 0; ne->c1_off = 0; ne->c1_off_hi = 0;
    if (e->bind_count) memcpy(b + bo, L->bind + e->bind, (size_t)e->bind_count * sizeof(dmsh_vk_bind));
    uint64_t o = 0;
    if (e->c1_len) { memcpy(b + blo, vka_shlib_c1(L, e), e->c1_len); o = ((uint64_t)e->c1_len + 15) & ~15ull; }
    dmsh_vk_module *nm = (dmsh_vk_module *)(b + mo);
    for (unsigned i = 0; i < e->mod_count; i++) {
        const dmsh_vk_module *m = &L->mod[e->mod + i];
        nm[i] = *m; nm[i].off = (uint32_t)o; nm[i].off_hi = (uint16_t)(o >> 32);
        memcpy(b + blo + o, L->blob + vka_shlib_mod_off(m), m->stored);
        o += ((uint64_t)m->stored + 15) & ~15ull;
    }
    if (!vka_shlib_check(out, b, blo + (size_t)blob, NULL, NULL, NULL, NULL, err, errn)) { free(b); memset(out, 0, sizeof *out); return 0; }
    out->mapped = 2; out->by_abi = L->by_abi; out->differs = L->differs;
    return 1;
}
void vka_shlib_close(vka_shlib *L) {
    free(L->hash);
    if (L->mapped == 2 && L->base) free((void *)L->base);
    else if (L->mapped && L->base) munmap((void *)L->base, L->size);
    memset(L, 0, sizeof *L);
}

uint64_t vka_shlib_key(const uint8_t md[8]) { uint64_t k = 0; for (int i = 0; i < 8; i++) k = k << 8 | md[i]; return k; }

const dmsh_vk_entry *vka_shlib_find(const vka_shlib *L, uint64_t key) {
    if (!L->h) return NULL;
    uint32_t lo = 0, hi = L->h->entry_count;
    while (lo < hi) {
        uint32_t m = lo + (hi - lo) / 2; uint64_t k = L->ent[m].key;
        if (k == key) return &L->ent[m];
        if (k < key) lo = m + 1; else hi = m;
    }
    return NULL;
}
static uint64_t eh_mix(const void *p, size_t n, uint64_t h) {   // 8 bytes a step (the stored modules of a game's shaders are tens of MB)
    const uint8_t *b = p; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, b + i, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
uint64_t vka_shlib_entry_hash(const vka_shlib *L, const dmsh_vk_entry *e) {
    _Atomic uint64_t *cached = L->hash ? &L->hash[e - L->ent] : NULL;
    if (cached) {
        uint64_t h = atomic_load_explicit(cached, memory_order_relaxed);
        if (h) return h;
    }
    dmsh_vk_entry z = *e; z.mod = 0; z.bind = 0; z.c1_off = 0; z.c1_off_hi = 0;
    uint64_t h = eh_mix("DMVKPC1", 8, 1469598103934665603ull);
    h = eh_mix(&z, sizeof z, h);
    h = eh_mix(L->bind + e->bind, (size_t)e->bind_count * sizeof(dmsh_vk_bind), h);
    if (e->c1_len) h = eh_mix(vka_shlib_c1(L, e), e->c1_len, h);
    for (unsigned i = 0; i < e->mod_count; i++) {
        dmsh_vk_module m = L->mod[e->mod + i]; const uint8_t *src = L->blob + vka_shlib_mod_off(&m);
        m.off = 0; m.off_hi = 0;
        h = eh_mix(&m, sizeof m, h); h = eh_mix(src, m.stored, h);
    }
    h ^= h >> 32;
    if (!h) h = 1;
    if (cached) atomic_store_explicit(cached, h, memory_order_relaxed);
    return h;
}
const dmsh_vk_module *vka_shlib_module(const vka_shlib *L, const dmsh_vk_entry *e, int variant) {
    for (unsigned i = 0; i < e->mod_count; i++) if (L->mod[e->mod + i].variant == variant) return &L->mod[e->mod + i];
    return NULL;
}

// DM_VK_SPV_OVERRIDE=<original.spv>:<patched.spv>[,...] (read once at the first module): a library module whose SPIR-V is byte for byte the original file is replaced by the
// patched one, on every path that unpacks it (the base module and every variant made from it), to test a hand-made fix of one shader's translation
static uint8_t *ov_read(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = sz > 0 ? malloc((size_t)sz) : NULL;
    if (b && fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); b = NULL; }
    fclose(f); *n = b ? (size_t)sz : 0; return b;
}
static int ov_n; static uint8_t *ov_orig[4], *ov_patched[4]; static size_t ov_no[4], ov_np[4];
static void ov_init(void) {
    const char *e = getenv("DM_VK_SPV_OVERRIDE"); char a[2048];
    if (e && strlen(e) < sizeof a) { strcpy(a, e); char *save = NULL;
        for (char *t = strtok_r(a, ",", &save); t && ov_n < 4; t = strtok_r(NULL, ",", &save)) { char *c = strchr(t, ':'); if (!c) continue; *c = 0;
            ov_orig[ov_n] = ov_read(t, &ov_no[ov_n]); ov_patched[ov_n] = ov_read(c + 1, &ov_np[ov_n]);
            if (ov_orig[ov_n] && ov_patched[ov_n]) fprintf(stderr, "[dm] spv override %d: on (original %zu bytes, patched %zu bytes)\n", ov_n, ov_no[ov_n], ov_np[ov_n]); else fprintf(stderr, "[dm] [RED] spv override %d: files not read (original %zu bytes, patched %zu bytes)\n", ov_n, ov_no[ov_n], ov_np[ov_n]); ov_n++; } }
}
static uint32_t *spv_override(uint32_t *w, size_t *nb) {   // DM_VK_SPV_OVERRIDE=<orig>:<patched>[,<orig>:<patched>...] (up to 4 pairs)
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, ov_init);
    for (int i = 0; i < ov_n; i++) {
        if (!ov_orig[i] || !ov_patched[i] || *nb != ov_no[i] || memcmp(w, ov_orig[i], ov_no[i])) continue;
        uint32_t *o = malloc(ov_np[i]); if (!o) return w;
        memcpy(o, ov_patched[i], ov_np[i]); free(w); *nb = ov_np[i];
        static _Atomic int nlog; if (atomic_fetch_add(&nlog, 1) < 8) fprintf(stderr, "[dm] spv override: a module replaced by patched file %d (%zu -> %zu bytes)\n", i, ov_no[i], ov_np[i]);
        return o;
    }
    return w;
}

// The device's subgroup operations (VkSubgroupFeatureFlags) once vka_dev.c knows them; until then (and in the tools) every edit applies
static _Atomic int64_t g_sg_ops = -1;
void vka_shlib_device_subgroup_ops(uint32_t ops) { atomic_store(&g_sg_ops, (int64_t)ops); }
#ifdef NX_PROFILE_EDITS
// A profile edit is validated on the driver it was measured with. One that declares a subgroup capability the device lacks is not applied: the subgroup-redux edits
// (task 99280b7b8aae78df, prepass mesh 65a079a285d693a0, colour mesh eb021183bf9b0092 and their kin) declare GroupNonUniformClustered, which Turnip reports (0x6ff)
// and Qualcomm's 512.676 on the Adreno 740 does not (0xbf); its compiler crashed in libllvm-qgl.so right after two of them were applied (2026-11-25). Returns the
// capability refused, or 0 when the module may go to this device
static uint32_t edit_needs_missing(const uint32_t *w, size_t nb) {
    int64_t ops = atomic_load(&g_sg_ops);
    if (ops < 0) return 0;
    static const struct { uint32_t cap, bit; } need[] = {{61, 0x1}, {62, 0x2}, {63, 0x4}, {64, 0x8}, {65, 0x10}, {66, 0x20}, {67, 0x40}, {68, 0x80}};
    for (size_t i = 5, nw = nb / 4; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw || op != 17) break;   // the capabilities lead the module
        if (len == 2) for (size_t k = 0; k < sizeof need / sizeof need[0]; k++) if (w[i + 1] == need[k].cap && !((uint64_t)ops & need[k].bit)) return need[k].cap;
        i += len;
    }
    return 0;
}
#endif

uint32_t *vka_shlib_spirv(const vka_shlib *L, const dmsh_vk_module *m, size_t *nbytes, char *err, size_t errn) {
    uint32_t *w = malloc(m->size);
    if (!w) { fail(err, errn, "%u bytes for a module", m->size); return NULL; }
    const uint8_t *src = L->blob + vka_shlib_mod_off(m);
    if (m->codec == DMSH_VK_CODEC_RAW) memcpy(w, src, m->size);
    else {
        size_t r = ZSTD_decompress(w, m->size, src, m->stored);
        if (ZSTD_isError(r) || r != m->size) { fail(err, errn, "zstd: %s (%zu of %u bytes)", ZSTD_isError(r) ? ZSTD_getErrorName(r) : "short frame", ZSTD_isError(r) ? 0 : r, m->size); free(w); return NULL; }
    }
    if (w[0] != 0x07230203u) { fail(err, errn, "not SPIR-V (first word %#x)", w[0]); free(w); return NULL; }
    size_t nb = m->size;
#ifdef NX_PROFILE_EDITS
    const char *enable = getenv("DM_VK_PROFILE_EDITS");
    if (enable && !strcmp(enable, "1")) {
        uint32_t *edited = vka_profile_edit(nx_shader_edits, (uintptr_t)nx_shader_edits_end - (uintptr_t)nx_shader_edits, w, nb, &nb, plat_sha256);
#ifdef NX_PROFILE_EDITS_OPTIONAL
        // ponytail: a module gets one edit, from the main table or else this one; chain them if a module ever needs both
        const char *optional = getenv("DM_VK_PROFILE_EDITS_OPTIONAL");
        if (!edited && !(optional && !strcmp(optional, "0")))
            edited = vka_profile_edit(nx_shader_edits_optional, (uintptr_t)nx_shader_edits_optional_end - (uintptr_t)nx_shader_edits_optional, w, nb, &nb, plat_sha256);
#endif
        uint32_t missing = edited ? edit_needs_missing(edited, nb) : 0;
        if (missing) {
            static _Atomic int nmiss;
            if (atomic_fetch_add(&nmiss, 1) < 8)
                fprintf(stderr, "[dm] [RED] shader optimization not applied (%u -> %zu bytes): it declares subgroup capability %u, which this device does not report; the module is used as translated\n", m->size, nb, missing);
            free(edited); edited = NULL; nb = m->size;
        }
        if (edited) {
            free(w); w = edited;
            if (LOG_ON(shader)) fprintf(stderr, "[dm] validated shader optimization applied (%u -> %zu bytes)\n", m->size, nb);
        }
    }
#endif
    w = spv_override(w, &nb);
    if (nbytes) *nbytes = nb;
    return w;
}
