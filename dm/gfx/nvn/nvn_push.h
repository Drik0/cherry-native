#pragma once
#include <stdint.h>
#include <string.h>
#include "dmsh_abi.h"

// NVN2 graphics block 0 is shared, blocks 1..5 belong to individual stages.
// Compute has its own two blocks. The translator packs each set into c[24].
enum { NVN_GFX_BLOCKS = 6, NVN_CS_BLOCKS = 2 };
typedef struct {
    uint8_t graphics[NVN_GFX_BLOCKS * DMSH_PUSH_SIZE], compute[NVN_CS_BLOCKS * DMSH_PUSH_SIZE];
} nvn_push;

static inline int nvn_push_range(int cs, uint64_t block, uint64_t off, uint64_t n) {
    return block < (cs ? NVN_CS_BLOCKS : NVN_GFX_BLOCKS) && off <= DMSH_PUSH_SIZE && n <= DMSH_PUSH_SIZE - off;
}
static inline int nvn_push_write(nvn_push *p, unsigned cs, unsigned offset, const void *data, unsigned n) {
    if (cs > 1 || !nvn_push_range(cs, offset / DMSH_PUSH_SIZE, offset % DMSH_PUSH_SIZE, n)) return 0;
    memcpy((cs ? p->compute : p->graphics) + offset, data, n);
    return 1;
}
// A shader may read a block before its first write. Bind the entire zero-initialized range.
static inline unsigned nvn_push_size(int cs) {
    return (cs ? NVN_CS_BLOCKS : NVN_GFX_BLOCKS) * DMSH_PUSH_SIZE;
}
