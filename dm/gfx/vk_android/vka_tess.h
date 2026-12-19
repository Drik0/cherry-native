#ifndef VKA_TESS_H
#define VKA_TESS_H
#include <stdint.h>
#include <string.h>

// NVN2 tessellation modes at draw time, from Elden Native 0.26 (github.com/0xm3trix/elden-native). The NVN2 translator path knows neither the domain nor the spacing nor the
// winding and writes triangles, equal spacing, so the program's own control sections say them here and the evaluation module is made to match (vka_shader.c tess_words).
// The value zero preserves NVN1's execution modes from the shader library.
enum { VKA_TESS_NV2 = 0x40, VKA_TESS_POINT = 0x20, VKA_TESS_CW = 0x08 };
enum { VKA_TESS_PRIMITIVE = 0x03, VKA_TESS_SPACING = 0x14 };
enum { VKA_TESS_QUADS = 1 };

// Elden Ring 1.0.1: the soft particle hulls write four outer and two inner
// levels. The cached evaluation modules declare triangles, cutting off the
// other half of the sprite as it rotates. Match both stages of each pair.
static inline int vka_er_soft_quad(uint64_t hull, uint64_t domain) {
    switch (domain) {
    case UINT64_C(0x477f1f80d4fe1459): return hull == UINT64_C(0xacae3f667193f6d1); // SoftMultiTexture_quad
    case UINT64_C(0xd82a5fa29c084adf): return hull == UINT64_C(0x6f3aed12098ea642); // SoftMultiTexture_octed
    case UINT64_C(0x56e1e96dc0258dcc): return hull == UINT64_C(0x1f0c4102bf1a10d7); // SoftBumpTexture_octed
    case UINT64_C(0x2a7143cff2fea0f9): return hull == UINT64_C(0xe134e935876e0171); // SoftTexture_quincunx
    default: return 0;
    }
}

// The low byte has the stage's values; the high byte marks the fields it declares.
static inline uint16_t vka_tess_decl(const uint8_t *ctl, uint32_t size) {
    if (!ctl || size < 0x58 + 32) return 0;
    uint32_t record[8];
    memcpy(record, ctl + 0x58, sizeof record);
    // (a primitive that is none of GL_TRIANGLES, GL_QUADS and GL_ISOLINES: not this record's layout, so nothing in it is taken)
    if (record[4] && record[0] != 0x0004 && record[0] != 0x0007 && record[0] != 0x8e7a) return 0;
    unsigned mask = (record[4] ? VKA_TESS_PRIMITIVE : 0) | (record[5] ? VKA_TESS_SPACING : 0) |
                    (record[6] ? VKA_TESS_POINT : 0) | (record[7] ? VKA_TESS_CW : 0);
    unsigned primitive = record[0] == 0x0007 ? 1 : record[0] == 0x8e7a ? 2 : 0;
    unsigned spacing = record[1] == 0x8e7c ? 4 : record[1] == 0x8e7b ? 16 : 0;
    unsigned mode = primitive | spacing | (record[2] ? VKA_TESS_POINT : 0) | (record[3] == 0x0900 ? VKA_TESS_CW : 0);
    return (uint16_t)((mask << 8) | VKA_TESS_NV2 | (mode & mask));
}

static inline unsigned vka_tess_mode(uint16_t domain, uint16_t hull) {
    if (!(domain & VKA_TESS_NV2)) return 0;
    const unsigned fields = VKA_TESS_PRIMITIVE | VKA_TESS_SPACING | VKA_TESS_POINT | VKA_TESS_CW;
    unsigned dm = (domain >> 8) & fields, hm = (hull >> 8) & fields;
    if (!(dm | hm)) return 0;   // neither stage declares anything: the module's own modes stay (triangles, as an undeclared domain reads beside a declared field)
    return VKA_TESS_NV2 | (domain & dm) | (hull & hm & ~dm);
}

static inline int vka_tess_mode_valid(unsigned mode) {
    return !mode || (mode >= VKA_TESS_NV2 && mode < 0x80 &&
        (mode & VKA_TESS_PRIMITIVE) <= 2 && (mode & VKA_TESS_SPACING) != VKA_TESS_SPACING);
}
#endif
