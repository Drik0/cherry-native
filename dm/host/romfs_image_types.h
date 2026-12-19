#pragma once
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

// Directory entries use a/b for the first child and child count; files use them for the offset or file ID, and size.
typedef struct { uint64_t a, b; uint32_t name; uint16_t nlen; uint8_t type, flags; } __attribute__((packed)) img_ent;
#ifdef __cplusplus
static_assert(sizeof(img_ent) == 24, "RomFS image entry layout");
#else
_Static_assert(sizeof(img_ent) == 24, "RomFS image entry layout");
#endif

typedef struct {
    int fd;
    uint64_t n, damaged;
    img_ent *e;
    const char *names;
    void *aux;
    void (*aux_free)(void *);
    ssize_t (*reader)(void *aux, uint64_t file, uint64_t offset, void *buf, size_t size);
} romfs_img;
