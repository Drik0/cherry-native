// The boot predictor (DM_VK_PREDICT; vka_prediction.inc): one whole recorded recipe for a declared program that no recipe names, the table of declared programs, and the
// formats of its two files. Free of Vulkan, so dm/host/tests/t_android_libsahead.c checks it
#pragma once
#include "vka_pwlist.h"
#include "vka_libsahead.h"
#include <stdatomic.h>

enum { VKPR_MAX = 32768,      // entries the prediction store keeps, at most (as many as declared programs: a profile's list holds ~12k)
       VKPR_SLOTS = 2 * VKPR_MAX,   // the store index's hash slots (at most half used, so a lookup always ends at a free one)
       VKPR_MB = 1024,        // DM_VK_PREDICT_MB's default: the prediction store's size on disk (<cache>.pstore; an entry holds one whole pipeline, its shared stages included)
       VKPR_DECLS = 32768, VKPR_DSLOTS = 65536, VKPR_PROBES = 32 };   // declared programs kept, their hash slots, the most slots one insert looks at
typedef struct { pwrec r; vka_gkey k; } vkpr_recipe;
typedef struct { const pwrec *r; unsigned state; } vkpr_row;
typedef struct {
    vkpr_row *rows;
    const pwrec **states;
    unsigned *total, *votes;
    unsigned n, ns;
    vkla_progs known[VKA_PW_MESH + 1];
    vkla_last stages[5];
} vkpr_model;

static inline int vkpr_family(int kind) { return vka_pw_is_compute(kind) ? VKA_PW_CS : kind; }
static inline int vkpr_shape(const pwrec *a, const pwrec *b) {
    if (vkpr_family(a->kind) != vkpr_family(b->kind)) return 0;
    for (int i = 0; i < 5; i++) if (!!a->key[i] != !!b->key[i]) return 0;
    return 1;
}
static inline int vkpr_state_cmp(const pwrec *a, const pwrec *b) {
    int d = a->kind - b->kind;
    if (!d && a->klen != b->klen) d = a->klen < b->klen ? -1 : 1;
    return d ? d : memcmp(a + 1, b + 1, a->klen);
}
static inline void vkpr_free(vkpr_model *m) {
    free(m->rows); free(m->states); free(m->total); free(m->votes);
    for (int i = 0; i <= VKA_PW_MESH; i++) free(m->known[i].k);
    for (int i = 0; i < 5; i++) free(m->stages[i].e);
}
// Input is the immutable, aligned result of pw_take, whose records passed vka_pw_rec_ok. Every record's program is known; an instanced record is never a donor (its
// variant shaders depend on a uniform binding no declaration names), nor a graphics record of the other vertex input path
static inline int vkpr_train(vkpr_model *m, const void *records, unsigned n, int vin_static, int (*keep_going)(void)) {
    m->rows = calloc(n ? n : 1, sizeof *m->rows); m->states = calloc(n ? n : 1, sizeof *m->states);
    m->total = calloc(n ? n : 1, sizeof *m->total); m->votes = calloc(n ? n : 1, sizeof *m->votes);
    if (!m->rows || !m->states || !m->total || !m->votes) return 0;
    const pwrec *r = records;
    for (unsigned i = 0; i < n; i++, r = (const pwrec *)((const char *)r + vka_pw_size(r))) {
        if (keep_going && !keep_going()) return 0;
        if (!vkla_prog_add(&m->known[vkpr_family(r->kind)], r->key)) return 0;
        if (r->inst[0] || r->inst[1]) continue;
        if (!vka_pw_is_compute(r->kind)) {
            const vka_gkey *k = (const vka_gkey *)(r + 1);
            if (k->vin_static != (uint32_t)vin_static || r->klen != (vin_static ? sizeof *k : offsetof(vka_gkey, va))) continue;
        }
        for (int slot = 0; slot < 5; slot++) {
            m->stages[slot].vsize = 1;
            if (!vkla_last_put(&m->stages[slot], r->key[slot], "1")) return 0;
        }
        unsigned j = 0;
        while (j < m->ns && !(vkpr_shape(m->states[j], r) && !vkpr_state_cmp(m->states[j], r))) j++;
        if (j == m->ns) m->states[m->ns++] = r;
        m->total[j]++;
        m->rows[m->n++] = (vkpr_row){r, j};
    }
    return 1;
}
// The state of the recorded recipes with the same occupied slots that shares the most shaders with p (then the most frequent, then the lowest bytes), p's shaders in it
static inline int vkpr_guess(vkpr_model *m, const pwrec *p, vkpr_recipe *out, unsigned *support) {
    if (vkla_prog_has(&m->known[vkpr_family(p->kind)], p->key)) return 0;
    memset(m->votes, 0, m->ns * sizeof *m->votes);
    for (unsigned i = 0; i < m->n; i++) {
        const pwrec *r = m->rows[i].r;
        if (!vkpr_shape(r, p)) continue;
        for (int j = 0; j < 5; j++) if (p->key[j] && p->key[j] == r->key[j]) m->votes[m->rows[i].state]++;
    }
    unsigned best = m->ns;
    for (unsigned i = 0; i < m->ns; i++) {
        if (!vkpr_shape(m->states[i], p)) continue;
        if (best == m->ns || m->votes[i] > m->votes[best] ||
            (m->votes[i] == m->votes[best] && (m->total[i] > m->total[best] ||
             (m->total[i] == m->total[best] && vkpr_state_cmp(m->states[i], m->states[best]) < 0)))) best = i;
    }
    if (best == m->ns) return 0;
    memset(out, 0, sizeof *out);
    memcpy(out, m->states[best], sizeof(pwrec) + m->states[best]->klen);
    out->r.bad = 0; out->r.inst[0] = out->r.inst[1] = 0; memcpy(out->r.key, p->key, sizeof p->key); *support = m->votes[best];
    return 1;
}

// The declared programs (raw stage keys, as nvnProgramSetShaders gave them), each once: the game's thread inserts with a few atomics into fixed arrays, no lock, no
// allocation, no I/O; a full table or a probe past VKPR_PROBES slots drops the declaration (no prediction for it). rec[i] may be read once ok[i] is set
typedef struct { _Atomic uint64_t slot[VKPR_DSLOTS]; uint64_t rec[VKPR_DECLS][5]; _Atomic uint8_t ok[VKPR_DECLS]; _Atomic uint32_t n; } vkpr_decls;
static inline uint64_t vkpr_decl_hash(const uint64_t keys[5]) { return vka_pw_fnv(keys, 5 * sizeof *keys, VKA_PW_FNV0) | 1; }
static inline int vkpr_declare(vkpr_decls *t, const uint64_t keys[5]) {   // 1 = a new entry
    if (!keys[0]) return 0;
    uint64_t h = vkpr_decl_hash(keys);
    for (uint32_t i = 0, s = (uint32_t)h & (VKPR_DSLOTS - 1); i < VKPR_PROBES; i++, s = (s + 1) & (VKPR_DSLOTS - 1)) {
        uint64_t v = atomic_load_explicit(&t->slot[s], memory_order_acquire);
        if (!v && atomic_compare_exchange_strong(&t->slot[s], &v, h)) {
            uint32_t n = atomic_fetch_add_explicit(&t->n, 1, memory_order_relaxed);
            if (n >= VKPR_DECLS) return 0;
            memcpy(t->rec[n], keys, sizeof t->rec[n]);
            atomic_store_explicit(&t->ok[n], 1, memory_order_release);
            return 1;
        }
        if (v == h) return 0;
    }
    return 0;
}
static inline uint32_t vkpr_decl_count(vkpr_decls *t) { uint32_t n = atomic_load_explicit(&t->n, memory_order_acquire); return n < VKPR_DECLS ? n : VKPR_DECLS; }

// <cache>.progs: the declarations of earlier runs of this game and build, in the order first met. Read only when every byte checks out (the header, the record count
// against the length, the checksum); anything else is ignored and the next save replaces it. The profile's bundled list (dm/games/<id>/vk_progs.bin, compiled into the
// host: dm/tools/vk_prewarm.py progs) has the same format with any build (any_build: its stage keys are the game's shader data, and one the library lacks predicts nothing)
typedef struct { char magic[8], title[17], build[33]; uint8_t pad[6]; uint32_t n, rec; uint64_t sum; } vkpr_progs_hdr;
static const char VKPR_PROGS_MAGIC[8] = "NXVKPRG2";
static inline void vkpr_progs_header(vkpr_progs_hdr *h, const char *title, const char *build) {
    memset(h, 0, sizeof *h); memcpy(h->magic, VKPR_PROGS_MAGIC, 8);
    for (size_t i = 0; title && title[i] && i + 1 < sizeof h->title; i++) h->title[i] = title[i];
    for (size_t i = 0; build && build[i] && i + 1 < sizeof h->build; i++) h->build[i] = build[i];
    h->rec = 5 * sizeof(uint64_t);
}
static inline void vkpr_progs_seal(vkpr_progs_hdr *h, const void *recs, uint32_t n) { h->n = n; h->sum = vka_pw_fnv(recs, (size_t)n * h->rec, VKA_PW_FNV0); }
static inline int64_t vkpr_progs_read(const void *d, size_t len, const vkpr_progs_hdr *want, int any_build) {   // the record count, -1 = not read
    vkpr_progs_hdr h;
    if (!d || len < sizeof h) return -1;
    memcpy(&h, d, sizeof h);
    if (memcmp(h.magic, want->magic, sizeof h.magic) || memcmp(h.title, want->title, sizeof h.title) || (!any_build && memcmp(h.build, want->build, sizeof h.build))) return -1;
    if (h.rec != want->rec || h.n > VKPR_DECLS || len - sizeof h != (size_t)h.n * h.rec) return -1;
    return vka_pw_fnv((const uint8_t *)d + sizeof h, len - sizeof h, VKA_PW_FNV0) == h.sum ? (int64_t)h.n : -1;
}
static inline int64_t vkpr_progs_check(const void *d, size_t len, const vkpr_progs_hdr *want) { return vkpr_progs_read(d, len, want, 0); }

// <cache>.pstore: the prediction store. The driver UUID and key layout must match. ps_open can restamp the library when its driver cache carries over. Entries appended in
// the boot hold, each a head (the recipe's and the blob's lengths, a checksum of both), the recipe (a prewarm list record and its key bytes) and the blob
// (vkGetPipelineCacheData of a cache that holds that one pipeline). A start reads the heads and recipes only (the index); a draw that needs one reads its blob
typedef struct { char magic[8]; uint8_t uuid[16]; uint64_t lib; uint32_t gkey_size, layout; } vkps_hdr;
typedef struct { uint32_t rlen, blen; uint64_t sum; } vkps_ent;
static const char VKPS_MAGIC[8] = "NXVKPS01";
enum { VKPS_RMAX = sizeof(pwrec) + sizeof(vka_gkey) };   // a recipe's bytes, at most
static inline void vkps_header(vkps_hdr *h, const uint8_t uuid[16], uint64_t lib) {
    memset(h, 0, sizeof *h); memcpy(h->magic, VKPS_MAGIC, 8); memcpy(h->uuid, uuid, 16);
    h->lib = lib; h->gkey_size = sizeof(vka_gkey); h->layout = vka_pw_layout();
}
static inline uint64_t vkps_sum(const void *rec, uint32_t rlen, const void *blob, uint32_t blen) { return vka_pw_fnv(blob, blen, vka_pw_fnv(rec, rlen, VKA_PW_FNV0)); }
// An entry's head and recipe at offset off of a file of size bytes (the blob is checked with the sum when it is loaded): 1 = a whole plain recipe whose blob is in the file
static inline int vkps_ent_ok(const vkps_ent *e, const uint8_t *rec, uint64_t off, uint64_t size) {
    if (e->rlen < sizeof(pwrec) || e->rlen > VKPS_RMAX || !e->blen || off + sizeof *e + e->rlen + e->blen > size) return 0;
    pwrec r; memcpy(&r, rec, sizeof r);
    return r.klen == e->rlen - sizeof r && !r.bad && !r.inst[0] && !r.inst[1] && vka_pw_rec_ok(&r, rec + sizeof r);
}
