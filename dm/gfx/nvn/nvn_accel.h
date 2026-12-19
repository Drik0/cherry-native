// NVN2 acceleration structures (ray tracing): the descriptor layouts of the SDK's public entry points. The replay traces no rays; a game still sizes its heap from the memory
// requirements and reads a compacted-size report back, so those two are answered (hle_nvn.c as_*)
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct {
    uint32_t flags, operation;
    const void *geometries;
    uint32_t count, _pad;
    uint64_t source, destination, destination_size, scratch, scratch_size;
} nvn_as_build;
typedef struct { uint32_t type, _pad; uint64_t address; } nvn_as_post;   // type 0: the compacted size, one u64 per build
_Static_assert(sizeof(nvn_as_build) == 64 && sizeof(nvn_as_post) == 16 && offsetof(nvn_as_build, count) == 0x10, "NVN2 acceleration structure descriptors");
// A 64-byte header and 64 bytes per geometry, 256-byte aligned: never 0, for an allocator that checks it
static inline uint64_t nvn_as_storage(uint32_t count) { return (64 + (uint64_t)count * 64 + 255) & ~UINT64_C(255); }
