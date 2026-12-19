// From Elden Native 0.26 (github.com/0xm3trix/elden-native).
// Elden Ring foliage. Keep the two alternating 8x8 masks and their coverage,
// but permute their samples inside each 2x2 screen cell to break up columns.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline int er_foliage_key(uint64_t key) {
    switch (key) {
    case UINT64_C(0x77661a7c47f3ab90):
    case UINT64_C(0xc9f357c54e529405):
    case UINT64_C(0xd262dc6a53b71188):
    case UINT64_C(0x3a53875efd246495):
    case UINT64_C(0x0ec7d9d2abdc46ae):
        return 1;
    default:
        return 0;
    }
}

// The hash uses unsigned wraparound. Two high bits independently flip the
// mask axes, with no frame seed or changes to material UVs.
typedef struct {
    uint32_t words[128], next;
    size_t n;
} er_mask_code;

static inline uint32_t er_mask_emit(er_mask_code *code, uint32_t op, uint32_t type, uint32_t a, uint32_t b) {
    // Zero is not a SPIR-V result ID. Unary conversions omit the second operand.
    uint32_t size = b ? 5 : 4;
    if (size > sizeof(code->words) / sizeof(code->words[0]) - code->n)
        return 0;
    uint32_t id = code->next++;
    uint32_t instruction[] = {size << 16 | op, type, id, a, b};
    memcpy(code->words + code->n, instruction, size * sizeof(uint32_t));
    code->n += size;
    return id;
}

// Return a new SPIR-V module or NULL if the expected coordinate sequence
// is absent. Some variants scale the same X/Y pair in two distinct branches.
static inline uint32_t *er_foliage_spv(const uint32_t *w, size_t n, size_t *out_n) {
    enum {
        TypeInt = 21,
        TypeFloat = 22,
        Constant = 43,
        Function = 54,
        Load = 61,
        FToU = 109,
        UToF = 112,
        IAdd = 128,
        FAdd = 129,
        IMul = 132,
        FMul = 133,
        FDiv = 136,
        Shr = 194,
        Xor = 198,
        And = 199,
        SelectionMerge = 247,
        Branch = 249,
        BranchConditional = 250
    };
    if (n < 5 || n > 65536 || w[0] != 0x07230203 || !w[3] || w[3] > 65536)
        return NULL;
    uint32_t u = 0, f = 0, half = 0, eighth = 0, xy[2] = {0};
    size_t fn = 0, mul[4], count = 0, insert = 0;
    for (size_t i = 5, len; i < n; i += len) {
        len = w[i] >> 16;
        if (!len || len > n - i)
            return NULL;
        unsigned op = w[i] & 65535;
        if (op == TypeInt && len == 4 && w[i + 2] == 32 && !w[i + 3])
            u = w[i + 1];
        if (op == TypeFloat && len == 3 && w[i + 2] == 32)
            f = w[i + 1];
        if (op == Constant && len == 4 && w[i + 1] == f) {
            if (w[i + 3] == 0x3f000000)
                half = w[i + 2];
            if (w[i + 3] == 0x3e000000)
                eighth = w[i + 2];
        }
        if (op == Function && !fn)
            fn = i;
        if (op == FMul && len == 5 && w[i + 1] == f && w[i + 4] == eighth) {
            if (count >= 4)
                return NULL;
            if (count < 2)
                xy[count] = w[i + 3];
            else if (xy[count % 2] != w[i + 3])
                return NULL;
            mul[count++] = i;
        }
    }
    if (!fn || !u || !f || !half || !eighth || (count != 2 && count != 4) || xy[0] == xy[1] || mul[0] <= fn)
        return NULL;
    // Both coordinates must be defined in the entry block, before any branch.
    unsigned seen = 0;
    for (size_t i = fn; i < mul[0]; i += w[i] >> 16) {
        unsigned op = w[i] & 65535;
        if (op == SelectionMerge || op == Branch || op == BranchConditional)
            break;
        if ((op == Load || op == FDiv) && (w[i] >> 16) >= 4 && w[i + 1] == f) {
            if (w[i + 2] == xy[0])
                seen |= 1;
            if (w[i + 2] == xy[1])
                seen |= 2;
            if (seen == 3) {
                insert = i + (w[i] >> 16);
                break;
            }
        }
    }
    if (!insert)
        return NULL;
    // Reserve IDs for unsigned constants and the integer cell hash.
    const uint32_t id = w[3];
    const uint32_t values[] = {1, 0x9e3779b9u, 0x85ebca6bu, 16, 0x7feb352du, 30, 31};
    enum { num_values = sizeof(values) / sizeof(values[0]), prefix = 4 * num_values };
    uint32_t constants[prefix], result[2];
    for (unsigned i = 0; i < num_values; i++) {
        constants[4 * i] = (4u << 16) | Constant;
        constants[4 * i + 1] = u;
        constants[4 * i + 2] = id + i;
        constants[4 * i + 3] = values[i];
    }
    er_mask_code code = {.next = id + num_values};
    uint32_t pixel[2], cell[2];
    for (unsigned axis = 0; axis < 2; axis++)
        pixel[axis] = er_mask_emit(&code, FToU, u, xy[axis], 0);
    for (unsigned axis = 0; axis < 2; axis++)
        cell[axis] = er_mask_emit(&code, Shr, u, pixel[axis], id);
    uint32_t hx = er_mask_emit(&code, IMul, u, cell[0], id + 1);
    uint32_t hy = er_mask_emit(&code, IMul, u, cell[1], id + 2);
    uint32_t h = er_mask_emit(&code, IAdd, u, hx, hy);
    uint32_t high = er_mask_emit(&code, Shr, u, h, id + 3);
    h = er_mask_emit(&code, Xor, u, h, high);
    h = er_mask_emit(&code, IMul, u, h, id + 4);
    for (unsigned axis = 0; axis < 2; axis++) {
        uint32_t bit = er_mask_emit(&code, Shr, u, h, id + 5 + axis);
        bit = er_mask_emit(&code, And, u, bit, id);
        uint32_t flipped = er_mask_emit(&code, Xor, u, pixel[axis], bit);
        uint32_t coord = er_mask_emit(&code, UToF, f, flipped, 0);
        result[axis] = er_mask_emit(&code, FAdd, f, coord, half);
    }
    if (!result[0] || !result[1])
        return NULL;
    size_t added = prefix + code.n, total = n + added;
    uint32_t *out = malloc(total * sizeof(*out));
    if (!out)
        return NULL;
    memcpy(out, w, fn * 4);
    memcpy(out + fn, constants, sizeof constants);
    memcpy(out + fn + prefix, w + fn, (insert - fn) * 4);
    memcpy(out + insert + prefix, code.words, code.n * 4);
    memcpy(out + insert + added, w + insert, (n - insert) * 4);
    out[3] = code.next;
    for (size_t i = 0; i < count; i++)
        out[mul[i] + added + 3] = result[i % 2];
    *out_n = total;
    return out;
}
