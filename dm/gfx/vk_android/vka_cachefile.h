// Cache publication shared by the driver blob, its shader stamp and the prewarm list.
// Compare exact bytes with bounded scratch space; neither cache size nor Vulkan cache-hit feedback proves equality.
#ifndef VKA_CACHEFILE_H
#define VKA_CACHEFILE_H
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static inline int vka_cache_header_matches(const void *data, size_t size, uint32_t version,
                                            uint32_t vendor, uint32_t device, const unsigned char uuid[16]) {
    uint32_t header[4];
    if (size < 32) return 0;
    memcpy(header, data, sizeof header);
    return header[0] >= 32 && header[0] <= size && header[1] == version &&
           header[2] == vendor && header[3] == device && !memcmp((const unsigned char *)data + 16, uuid, 16);
}

// The writer publishes by rename. This mapping holds that inode through cache creation,
// including when a newer snapshot replaces the path.
static inline const void *vka_cache_map(const char *path, size_t *size) {
    *size = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    void *data = MAP_FAILED;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 32 && (uint64_t)st.st_size <= SIZE_MAX) {
        data = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (data != MAP_FAILED) *size = (size_t)st.st_size;
    }
    close(fd);
    return data == MAP_FAILED ? NULL : data;
}

// A cache file's pages out of the page cache (clean ones; a synced file has no others): read once at the start (the driver copies it into its own heap) or
// written by a save, the file is not read again this run, but its pages stayed, hundreds of MB that the kernel weighed against the game's own memory (swappiness
// 100 on the Thor: Ocarina's 389 MB cache beside 1.2 GB of the game in zram, and 1.2 s frames of major faults in the Water Temple, 2026-11-30)
static inline void vka_cache_drop_pages(int fd) {
#ifdef POSIX_FADV_DONTNEED
    if (fd >= 0) posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
#else
    (void)fd;
#endif
}
static inline void vka_cache_drop_file(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { vka_cache_drop_pages(fd); close(fd); }
}

static inline int vka_cache_equal(const char *path, const void *bytes, size_t size) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    struct stat st;
    int same = !fstat(fileno(f), &st) && S_ISREG(st.st_mode) && st.st_size >= 0 && (uint64_t)st.st_size == size;
    unsigned char block[65536];
    const unsigned char *p = bytes;
    for (size_t off = 0; same && off < size;) {
        size_t n = size - off < sizeof block ? size - off : sizeof block;
        same = fread(block, 1, n, f) == n && !memcmp(block, p + off, n);
        off += n;
    }
    if (same) same = fgetc(f) == EOF && !ferror(f);
    fclose(f);
    return same;
}

// Vulkan needs a single contiguous output address. Large blobs use shared file pages so
// the driver can fill their final on-disk representation directly.
enum { VKA_CACHE_FILE_THRESHOLD = 64u << 20 };
typedef struct {
    void *data;
    size_t capacity;
    int fd;
    char tmp[1200];
} vka_cache_snapshot;

static inline void vka_cache_snapshot_close(vka_cache_snapshot *s) {
    if (s->data) munmap(s->data, s->capacity);
    if (s->fd >= 0) {
        if (s->tmp[0]) unlink(s->tmp);
        close(s->fd);
    }
    s->data = NULL;
    s->fd = -1;
}

static inline int vka_cache_reserve(int fd, off_t length) {
#ifdef __APPLE__
    fstore_t space = {.fst_flags = F_ALLOCATEALL, .fst_posmode = F_PEOFPOSMODE, .fst_length = length};
    return !fcntl(fd, F_PREALLOCATE, &space) && !ftruncate(fd, length);
#else
    // ftruncate alone permits holes. A later ENOSPC in the driver's mapped writes would be SIGBUS.
    int err;
    do { err = posix_fallocate(fd, 0, length); } while (err == EINTR);
    return !err;
#endif
}

static inline int vka_cache_snapshot_alloc(vka_cache_snapshot *s, const char *path, size_t size, int file) {
    s->capacity = size;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    if (file) {
        if ((off_t)size <= 0 || (uint64_t)(off_t)size != size) return 0;
        int n = snprintf(s->tmp, sizeof s->tmp, "%s.snapshot", path);
        if (n < 0 || (size_t)n >= sizeof s->tmp) return 0;
        // A killed saver leaves exactly one reusable staging inode. Never truncate a competing
        // writer's mapping, or a descriptor for a staging inode that already became the live cache.
        int fd = open(s->tmp, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) return 0;
        struct stat st, named;
        if (flock(fd, LOCK_EX | LOCK_NB) || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
            lstat(s->tmp, &named) || st.st_dev != named.st_dev || st.st_ino != named.st_ino) {
            close(fd);
            return 0;
        }
        s->fd = fd;
        if (ftruncate(fd, 0) || !vka_cache_reserve(fd, (off_t)size)) return 0;
        flags = MAP_SHARED;
    }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, flags, s->fd, 0);
    if (data == MAP_FAILED) return 0;
    s->data = data;
    return 1;
}

static inline int vka_cache_snapshot_open(vka_cache_snapshot *s, const char *path, size_t size) {
    return vka_cache_snapshot_alloc(s, path, size, size >= VKA_CACHE_FILE_THRESHOLD);
}

static inline int vka_cache_snapshot_publish(vka_cache_snapshot *s, const char *path, size_t size, int (*cancelled)(void)) {
    if (cancelled()) return 0;
    if (vka_cache_equal(path, s->data, size)) return cancelled() ? 0 : 2;
    // Release the mapping before syncing the file. Only initialized driver bytes are published.
    if (munmap(s->data, s->capacity)) return 0;
    s->data = NULL;
    if ((size != s->capacity && ftruncate(s->fd, (off_t)size)) || fsync(s->fd) || cancelled() || rename(s->tmp, path)) return 0;
    s->tmp[0] = 0;
    vka_cache_drop_pages(s->fd);   // (synced: every page clean, dropped now instead of crowding the game out)
    return 1;
}

// 0: publication failed; 1: replaced; 2: the file already contains these exact bytes (no write).
static inline int vka_cache_publish(const char *path, const void *bytes, size_t size, int discard_pages, int (*cancelled)(void)) {
    if (vka_cache_equal(path, bytes, size)) return cancelled && cancelled() ? 0 : 2;
    char tmp[1200];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (n < 0 || (size_t)n >= sizeof tmp) return 0;
    FILE *file = fopen(tmp, "wb");
    if (!file) return 0;
    int ok = 1;
    for (size_t off = 0; off < size;) {
        const size_t chunk = 4u << 20;   // page-aligned on Android, including 16 KiB page devices
        size_t len = size - off;
        if (discard_pages && len > chunk) len = chunk;
        const unsigned char *ptr = (const unsigned char *)bytes + off;
        if ((cancelled && cancelled()) || fwrite(ptr, 1, len, file) != len) { ok = 0; break; }
        // The blob occupies its own anonymous mapping. The kernel has consumed these bytes.
        if (discard_pages) madvise((void *)ptr, len, MADV_DONTNEED);
        off += len;
    }
    if (fclose(file) == 0 && ok && (!cancelled || !cancelled()) && !rename(tmp, path)) return 1;
    unlink(tmp);
    return 0;
}
// Whether a due save can leave the driver's cache alone (vka_pso.c save_now): its file is this cache as it was last read or written (synced), and the driver reports
// the size it reported then (a size query copies nothing). A driver's pipeline cache only gains objects (Mesa's vk_pipeline_cache drops none), so the same size is the
// same set of pipelines. size_now 0: the query failed. 0 = take a snapshot
static inline int vka_cache_same_size(int synced, size_t size_then, size_t size_now) { return synced && size_then && size_now == size_then; }
static inline int vka_cache_replace(const char *path, const void *bytes, size_t size) {
    return vka_cache_publish(path, bytes, size, 0, NULL);
}
#endif
