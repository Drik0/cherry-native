#pragma once
#include "romfs_image_types.h"

#ifdef DM_NXFORMAT
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((visibility("default"))) int nx_image_is_spec(const char *path);
__attribute__((visibility("default"))) romfs_img *nx_image_open(const char *path, char *why, size_t why_size);
int nx_image_validate(int fd, uint64_t title, uint32_t version,
                      const char *const *modules, const char *const *builds, size_t count,
                      char identity[65], char *why, size_t why_size);
#ifdef __cplusplus
}
#endif
#else
#define nx_image_is_spec(path) 0
#endif
