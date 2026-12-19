// From Elden Native 0.26 (github.com/0xm3trix/elden-native).
// Apply a soft density limit to the fog composite, keeping the scattering
// contribution and both blend factors in sync. Other passes are untouched.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ER_HAZE_KEY UINT64_C(0xf985710a48af7e9e)

static inline uint32_t *er_haze_spv(const uint32_t *w, size_t n, size_t *out_n) {
    // IDs below describe the two known modules (float and retyped output).
    // Do not apply the rewrite to another translation of the same shader.
    if (n != 2456 && n != 2504) return NULL;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < n; ++i)
        hash = (hash ^ w[i]) * 16777619u;
    if (hash != 0x3666ca28u && hash != 0xd157178cu) return NULL;
    enum {
        Float = 4,
        GLSL = 459,
        Constant = 43,
        Bitcast = 124,
        Copy = 83,
        Add = 129,
        Sub = 131,
        Mul = 133,
        Div = 136,
        Ext = 12,
        FClamp = 43
    };
    size_t fn = 0, casts[3] = {0}, alpha[2] = {0}, na = 0;
    for (size_t i = 5, len; i < n; i += len) {
        len = w[i] >> 16;
        if (!len || len > n - i) return NULL;
        unsigned op = w[i] & 65535;
        if (op == 54 && !fn) fn = i;
        if (op == Bitcast && len == 4 && w[i + 1] == Float && w[i + 3] >= 925 && w[i + 3] <= 927) casts[w[i + 3] - 925] = i;
        if (op == Bitcast && len == 4 && w[i + 1] == Float && w[i + 3] == 924 && na < 2) alpha[na++] = i;
    }
    if (na != 2 || alpha[0] <= casts[2] || !fn || fn >= casts[0] || casts[0] >= casts[1] || casts[1] >= casts[2])
        return NULL;
    // In linear space, opacity p becomes p / (1 + 4p). The source
    // is premultiplied, so scale the scattered light by the same ratio.
    const float values[] = {0.2126f, 0.7152f, 0.0722f, 1.0f, 4.0f, 0.0f, 0.90f};
    enum { count = sizeof(values) / sizeof(values[0]), prefix = 4 * count };
    const uint32_t c = w[3], r = c + count;
    uint32_t code[] = {
        4u << 16 | Bitcast, Float, r, 925,
        4u << 16 | Bitcast, Float, r + 1, 926,
        4u << 16 | Bitcast, Float, r + 2, 927,
        5u << 16 | Mul, Float, r + 3, r, c,
        5u << 16 | Mul, Float, r + 4, r + 1, c + 1,
        5u << 16 | Mul, Float, r + 5, r + 2, c + 2,
        5u << 16 | Add, Float, r + 6, r + 3, r + 4,
        5u << 16 | Add, Float, r + 7, r + 6, r + 5,
        4u << 16 | Bitcast, Float, r + 8, 924,
        8u << 16 | Ext, Float, r + 9, GLSL, FClamp, r + 8, c + 5, c + 3,
        5u << 16 | Sub, Float, r + 10, c + 3, r + 9,
        5u << 16 | Mul, Float, r + 11, r + 10, c + 4,
        5u << 16 | Add, Float, r + 12, c + 3, r + 11,
        5u << 16 | Div, Float, r + 13, c + 3, r + 12,
        5u << 16 | Mul, Float, r + 14, r + 10, r + 13,
        5u << 16 | Sub, Float, r + 15, c + 3, r + 14,
    };
    const size_t body = sizeof(code) / sizeof(*code), added = prefix + body + 3 * 20;
    uint32_t *out = malloc((n + added) * sizeof(*out));
    if (!out) return NULL;
    memcpy(out, w, fn * 4);
    out[3] = r + 28;
    uint32_t *p = out + fn;
    for (unsigned i = 0; i < count; ++i) {
        *p++ = 4u << 16 | Constant;
        *p++ = Float;
        *p++ = c + i;
        memcpy(p++, values + i, sizeof(float));
    }
    memcpy(p, w + fn, (casts[0] - fn) * 4);
    p += casts[0] - fn;
    memcpy(p, code, sizeof(code));
    p += body;
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t t = r + 16 + i * 4;
        uint32_t mix[] = {
            5u << 16 | Sub, Float, t, r + 7, r + i,
            5u << 16 | Mul, Float, t + 1, t, c + 6,
            5u << 16 | Add, Float, t + 2, r + i, t + 1,
            5u << 16 | Mul, Float, t + 3, t + 2, r + 13,
        };
        memcpy(p, mix, sizeof(mix));
        p += 20;
    }
    memcpy(p, w + casts[0], (n - casts[0]) * 4);
    for (unsigned i = 0; i < 3; ++i) {
        out[casts[i] + added] = 4u << 16 | Copy;
        out[casts[i] + added + 3] = r + 19 + i * 4;
    }
    for (unsigned i = 0; i < 2; ++i) {
        out[alpha[i] + added] = 4u << 16 | Copy;
        out[alpha[i] + added + 3] = r + 15;
    }
    *out_n = n + added;
    return out;
}
