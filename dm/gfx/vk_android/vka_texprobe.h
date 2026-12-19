// Texture experiments (vka_tex.c). No image references or guest reads. Host tests: t_android_texlimit.
#pragma once
#include <stdint.h>

// A FIFO of victims, indexed by serial. Links are slot + 1. A creation consumes its serial even on a mismatch:
// an old description cannot match a later lifetime. The descriptor includes the first level and the image scale.
enum { RC_BASE, RC_SAVER, RC_AGE, RC_DRAIN, RC_OVERWRITE, RC_RELEASE, RC_REASONS, RC_N = 4096 };
typedef struct { uint64_t serial, gen, addr, size, desc; } rc_key;
typedef struct {
    rc_key key;
    uint64_t frame, bytes, ns, stamp, gw, cold, cold_ns;
    uintptr_t blk;
    uint16_t next;
    uint8_t reason, tracked, repeat, credited;
} rc_victim;
typedef struct {
    rc_victim v[RC_N];
    uint16_t head[RC_N];
    unsigned at, collisions, drops;
} rc_ring;

static inline rc_victim *rc_pop(rc_ring *r, uint64_t serial) {
    uint16_t *p = &r->head[serial % RC_N];
    while (*p) {
        rc_victim *v = &r->v[*p - 1];
        if (v->key.serial == serial) { *p = v->next; v->next = 0; return v; }
        p = &v->next;
    }
    return 0;
}
static inline void rc_put(rc_ring *r, rc_victim v) {
    rc_victim *prev = rc_pop(r, v.key.serial);
    if (prev) prev->key.serial = 0;
    rc_victim *old = &r->v[r->at];
    if (old->key.serial && rc_pop(r, old->key.serial)) r->drops++;
    uint16_t *p = &r->head[v.key.serial % RC_N];
    if (*p) r->collisions++;
    v.next = *p; *p = (uint16_t)(r->at + 1);
    *old = v; r->at = (r->at + 1) % RC_N;
}
static inline rc_victim *rc_take(rc_ring *r, rc_key key) {
    rc_victim *v = rc_pop(r, key.serial);
    if (!v) return 0;
    v->key.serial = 0;
    return key.gen && v->key.gen == key.gen && v->key.addr == key.addr && v->key.size == key.size && v->key.desc == key.desc ? v : 0;
}

// One hint covers [a,e) in each layer, not the skipped levels between. Charge whole pages even for partial edges.
enum { RA_N = 256, RA_LEAD = 1 << 20, RA_GROUP = 8 };
typedef struct { uintptr_t a, e, step; uint32_t n; uint64_t gen; } ra_range;
typedef struct { ra_range r; uint64_t queued, started; unsigned bytes; int pending, group; } ra_hint;
typedef struct { ra_hint h[RA_N]; unsigned bytes; } ra_book;
static inline int ra_find(const ra_book *b, ra_range r) {
    if (!b->bytes || !r.gen) return -1;
    for (int i = 0; i < RA_N; i++) {
        const ra_range *p = &b->h[i].r;
        if (p->gen == r.gen && p->a == r.a && p->e == r.e && p->step == r.step && p->n == r.n) return i;
    }
    return -1;
}
enum { RA_DUP = -1, RA_CAP = -2, RA_FULL = -3 };
static inline int ra_book_hint(ra_book *b, ra_range r, uintptr_t pg) {
    if (ra_find(b, r) >= 0) return RA_DUP;
    if (!r.gen || !r.n || r.e <= r.a || r.n > RA_LEAD / pg) return RA_CAP;
    uintptr_t bytes = 0;
    for (unsigned i = 0; i < r.n; i++) {
        uintptr_t a = r.a + i * r.step, e = r.e + i * r.step;
        uintptr_t lo = a & ~(pg - 1), hi = (e + pg - 1) & ~(pg - 1);
        if (hi <= lo || hi - lo > RA_LEAD - b->bytes - bytes) return RA_CAP;
        bytes += hi - lo;
    }
    for (int i = 0; i < RA_N; i++) if (!b->h[i].bytes) {
        b->h[i] = (ra_hint){.r = r, .bytes = (unsigned)bytes, .pending = 1, .group = 1};
        b->bytes += (unsigned)bytes; return i;
    }
    return RA_FULL;
}
// The helper can still be queued when the draw finishes, or already done when the serial get asks again.
static inline void ra_release(ra_book *b, int i, int helper) {
    ra_hint *h = &b->h[i];
    if (helper) h->pending = 0; else h->group = 0;
    if (!h->group && !h->pending) { b->bytes -= h->bytes; *h = (ra_hint){0}; }
}
