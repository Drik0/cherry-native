#include "nx_image.h"
#include <nx_reader.hpp>
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>
#include <charconv>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__ANDROID__)
#include <jni.h>
#endif

namespace {
constexpr size_t read_limit = 1024 * 1024;
constexpr std::string_view suffix = "/game.nx:";
constexpr uint8_t snapshot_base = 0, snapshot_update = 1, snapshot_standalone_update = 3;

class FdSource final : public nx::RandomAccessSource {
    const int fd;
    uint64_t length = 0;
public:
    explicit FdSource(int source) : fd(fcntl(source, F_DUPFD_CLOEXEC, 0)) {
        struct stat st;
        if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0)
            length = static_cast<uint64_t>(st.st_size);
    }
    ~FdSource() override { if (fd >= 0) close(fd); }
    uint64_t size() const noexcept override { return length; }
    bool read_at(uint64_t offset, uint8_t *dst, size_t size) override {
        if (offset > length || size > length - offset) return false;
        while (size) {
            const auto got = pread(fd, dst, size, static_cast<off_t>(offset));
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) return false;
            offset += got;
            dst += got;
            size -= got;
        }
        return true;
    }
};

bool decode(void *, const uint8_t *frame, size_t size, uint8_t *out, size_t cap,
            size_t *written, size_t *consumed) {
    ZSTD_frameHeader h;
    if (ZSTD_getFrameHeader(&h, frame, size) != 0 || h.frameType != ZSTD_frame ||
        h.dictID || h.windowSize > read_limit || ZSTD_findFrameCompressedSize(frame, size) != size)
        return false;
    const auto decoded = ZSTD_decompress(out, cap, frame, size);
    if (ZSTD_isError(decoded)) return false;
    *written = decoded;
    *consumed = size;
    return true;
}

struct Image {
    FdSource source;
    std::optional<nx::Archive> archive;
    std::string names;
    explicit Image(int fd) : source(fd) {
        if (!source.size()) throw std::runtime_error("The NX archive must be a readable local file.");
        nx::OpenOptions options;
        options.max_manifest_bytes = 64 * read_limit;
        options.max_index_bytes = 96 * read_limit;
        options.max_total_snapshot_nodes = 2'000'000;
        options.max_total_snapshot_path_bytes = 128 * read_limit;
        options.max_cached_block_bytes = 16 * read_limit;
        options.max_cached_blocks = 256;
        options.max_read_bytes = read_limit;
        options.zstd = decode;
        auto result = nx::Archive::open(source, options);
        if (!result) throw std::runtime_error(result.error.message);
        archive.emplace(std::move(*result.value));
        auto mounted = archive->mount();
        if (!mounted) throw std::runtime_error(mounted.error.message);
    }
};

std::string hex(const uint8_t *bytes, size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string value(size * 2, '0');
    for (size_t i = 0; i < size; ++i) {
        value[2 * i] = digits[bytes[i] >> 4];
        value[2 * i + 1] = digits[bytes[i] & 15];
    }
    return value;
}

struct Spec {
    int fd = -1;
    std::string_view identity;
};

Spec parse(std::string_view path) {
    if (path.substr(0, 3) != "fd:") return {};
    const auto separator = path.find('/');
    if (separator == path.npos || path.substr(separator, suffix.size()) != suffix) return {};
    Spec spec;
    const auto end = path.data() + separator;
    const auto fd = std::from_chars(path.data() + 3, end, spec.fd);
    spec.identity = path.substr(separator + suffix.size());
    if (fd.ec != std::errc() || fd.ptr != end || spec.fd < 0 || spec.identity.size() != 64 ||
        spec.identity.find_first_not_of("0123456789abcdef") != spec.identity.npos) return {};
    return spec;
}

nx::DirectoryHandle romfs(nx::Archive &arc, uint32_t snapshot) {
    const auto root = arc.root_directory(snapshot);
    const auto dir = root ? arc.lookup(*root.value, "romfs") : nx::Result<nx::DirectoryEntryView>{};
    if (!dir || dir.value->type != nx::EntryType::directory)
        throw std::runtime_error("NX needs an extracted RomFS. Convert the original NUP or extracted game files.");
    return dir.value->directory;
}

void check_build(nx::Archive &arc, uint32_t snapshot, std::string_view name, std::string_view build) {
    if (name.empty() || name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != name.npos ||
        name == "." || name == ".." || (build.size() != 32 && build.size() != 64) ||
        build.find_first_not_of("0123456789abcdef") != build.npos)
        throw std::runtime_error("The compiled pack has an invalid module build ID.");
    const auto file = arc.resolve_file(snapshot, "exefs/" + std::string(name));
    uint8_t header[0x60];
    if (!file || file.value->size < sizeof header ||
        !arc.read_file(file.value->id, 0, sizeof header, header, sizeof header) ||
        memcmp(header, "NSO0", 4) || hex(header + 0x40, 32).compare(0, build.size(), build) != 0)
        throw std::runtime_error("The NX archive has a different or missing build of " + std::string(name) + ".");
}

uint32_t select_snapshot(nx::Archive &arc, uint64_t title, uint32_t version,
                         const char *const *modules, const char *const *builds, size_t count) {
    if (!count) throw std::runtime_error("The compiled pack needs module build IDs.");
    std::optional<uint32_t> selected;
    for (uint32_t i = 0; i < arc.snapshots().size(); ++i) {
        const auto &snap = arc.snapshots()[i];
        if (snap.numeric_version != version || snap.program_index >= arc.programs().size()) continue;
        if (version == 0 ? snap.type != snapshot_base :
            snap.type != snapshot_update && snap.type != snapshot_standalone_update) continue;
        const auto &prog = arc.programs()[snap.program_index];
        if (prog.id != title || arc.applications()[prog.application_index].id != title) continue;
        if (selected) throw std::runtime_error("This NX archive has multiple snapshots for this game version.");
        selected = i;
    }
    if (!selected) throw std::runtime_error("This NX archive does not contain the game's prepared version.");
    romfs(arc, *selected);
    for (size_t i = 0; i < count; ++i) check_build(arc, *selected, modules[i], builds[i]);
    return *selected;
}

std::string snapshot_identity(nx::Archive &arc, uint32_t snapshot) {
    const auto &id = arc.snapshots()[snapshot].identity;
    return hex(id.data(), id.size());
}

ssize_t read_image(void *aux, uint64_t file, uint64_t offset, void *dst, size_t size) {
    auto &arc = *static_cast<Image *>(aux)->archive;
    size = std::min(size, read_limit);
    const auto res = arc.read_file({static_cast<uint32_t>(file)}, offset, size, static_cast<uint8_t *>(dst), size);
    if (!res || res.bytes != size) {
        errno = EIO;
        return -1;
    }
    return static_cast<ssize_t>(res.bytes);
}

void delete_image(void *aux) { delete static_cast<Image *>(aux); }

romfs_img *make_image(std::unique_ptr<Image> state, uint32_t snapshot) {
    auto &arc = *state->archive;
    struct Node { img_ent entry; nx::DirectoryHandle dir; };
    std::vector<Node> nodes{{{}, romfs(arc, snapshot)}};
    // Each directory's children form a contiguous sorted range in the host index.
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].entry.type) continue;
        const auto first = nodes.size();
        const auto status = arc.enumerate(nodes[i].dir, [&](const nx::DirectoryEntryView &item) {
            if (item.name.empty() || item.name.size() > 0x300 || item.name == "." || item.name == ".." ||
                item.name.find('/') != item.name.npos || item.name.find('\0') != item.name.npos ||
                state->names.size() > UINT32_MAX - item.name.size())
                throw std::runtime_error("Unsupported path in the NX RomFS.");
            img_ent entry{};
            entry.name = static_cast<uint32_t>(state->names.size());
            entry.nlen = static_cast<uint16_t>(item.name.size());
            entry.type = item.type == nx::EntryType::file;
            if (entry.type) {
                entry.a = item.file.value;
                entry.b = item.size;
            }
            state->names.append(item.name);
            nodes.push_back({entry, item.directory});
            return true;
        });
        if (!status) throw std::runtime_error(status.error.message);
        nodes[i].entry.a = first;
        nodes[i].entry.b = nodes.size() - first;
    }
    const auto free_ptr = [](void *ptr) { free(ptr); };
    std::unique_ptr<romfs_img, decltype(free_ptr)> out(static_cast<romfs_img *>(calloc(1, sizeof(romfs_img))), free_ptr);
    if (!out) throw std::bad_alloc();
    out->e = static_cast<img_ent *>(malloc(nodes.size() * sizeof(img_ent)));
    if (!out->e) throw std::bad_alloc();
    for (size_t i = 0; i < nodes.size(); ++i) out->e[i] = nodes[i].entry;
    out->n = nodes.size();
    out->fd = -1;
    out->names = state->names.c_str();
    out->reader = read_image;
    out->aux_free = delete_image;
    out->aux = state.release();
    return out.release();
}
}

int nx_image_is_spec(const char *path) {
    return path && std::string_view(path).substr(0, 3) == "fd:" && std::string_view(path).find(suffix) != std::string_view::npos;
}

romfs_img *nx_image_open(const char *path, char *why, size_t why_size) {
    try {
        const auto spec = parse(path);
        if (spec.fd < 0) throw std::runtime_error("Invalid NX mount spec.");
        auto state = std::make_unique<Image>(spec.fd);
        const auto &snapshots = state->archive->snapshots();
        for (uint32_t i = 0; i < snapshots.size(); ++i) {
            const auto &id = snapshots[i].identity;
            if (hex(id.data(), id.size()) == spec.identity) return make_image(std::move(state), i);
        }
        throw std::runtime_error("This NX archive changed. Select it again in the game's Storage settings.");
    } catch (const std::exception &e) {
        snprintf(why, why_size, "%s", e.what());
        errno = EINVAL;
        return nullptr;
    }
}

int nx_image_validate(int fd, uint64_t title, uint32_t version,
                      const char *const *modules, const char *const *builds, size_t count,
                      char identity[65], char *why, size_t why_size) {
    try {
        Image image(fd);
        auto &arc = *image.archive;
        const auto snapshot = select_snapshot(arc, title, version, modules, builds, count);
        snprintf(identity, 65, "%s", snapshot_identity(arc, snapshot).c_str());
        return 1;
    } catch (const std::exception &e) {
        snprintf(why, why_size, "%s", e.what());
        return 0;
    }
}

#if defined(__ANDROID__)
extern "C" JNIEXPORT jstring JNICALL
Java_dev_nxnative_android_NxPlayback_validate(JNIEnv *env, jclass, jint fd, jlong title, jlong version,
                                                jobjectArray rows, jobjectArray paths, jobjectArray prefixes) {
    try {
        const jsize count = env->GetArrayLength(rows);
        std::vector<std::string> values;
        values.reserve(count);
        for (jsize i = 0; i < count; ++i) {
            auto value = static_cast<jstring>(env->GetObjectArrayElement(rows, i));
            if (!value) return nullptr;
            const char *utf = env->GetStringUTFChars(value, nullptr);
            if (!utf) return nullptr;
            try { values.emplace_back(utf); }
            catch (...) { env->ReleaseStringUTFChars(value, utf); throw; }
            env->ReleaseStringUTFChars(value, utf);
            env->DeleteLocalRef(value);
        }
        std::vector<const char *> modules, builds;
        for (auto &row : values) {
            const auto eq = row.find('=');
            if (eq == row.npos) throw std::runtime_error("Invalid compiled pack build row.");
            row[eq] = '\0';
            modules.push_back(row.c_str());
            builds.push_back(row.c_str() + eq + 1);
        }
        Image image(fd);
        auto &arc = *image.archive;
        const auto snapshot = select_snapshot(arc, static_cast<uint64_t>(title), static_cast<uint32_t>(version),
                                              modules.data(), builds.data(), modules.size());
        const auto marker_count = env->GetArrayLength(paths);
        for (jsize i = 0; i < marker_count; ++i) {
            auto path = static_cast<jstring>(env->GetObjectArrayElement(paths, i));
            auto prefix = static_cast<jbyteArray>(env->GetObjectArrayElement(prefixes, i));
            if (!path || !prefix) return nullptr;
            const char *utf = env->GetStringUTFChars(path, nullptr);
            if (!utf) return nullptr;
            std::string name;
            try { name = utf; }
            catch (...) { env->ReleaseStringUTFChars(path, utf); throw; }
            env->ReleaseStringUTFChars(path, utf);
            const auto file = arc.resolve_file(snapshot, "romfs/" + name);
            const auto size = static_cast<size_t>(env->GetArrayLength(prefix));
            if (!file || size != std::min<uint64_t>(file.value->size, read_limit))
                throw std::runtime_error("The NX archive has a missing or different RomFS marker: " + name);
            std::vector<uint8_t> got(size), expected(size);
            if (size) {
                env->GetByteArrayRegion(prefix, 0, static_cast<jsize>(size), reinterpret_cast<jbyte *>(expected.data()));
                if (env->ExceptionCheck()) return nullptr;
                const auto result = arc.read_file(file.value->id, 0, size, got.data(), size);
                if (!result || result.bytes != size || got != expected)
                    throw std::runtime_error("The NX archive has a different RomFS marker: " + name);
            }
            env->DeleteLocalRef(prefix);
            env->DeleteLocalRef(path);
        }
        return env->NewStringUTF(snapshot_identity(arc, snapshot).c_str());
    } catch (const std::exception &e) {
        const auto io = env->FindClass("java/io/IOException");
        if (io) env->ThrowNew(io, e.what());
        return nullptr;
    }
}
#endif
