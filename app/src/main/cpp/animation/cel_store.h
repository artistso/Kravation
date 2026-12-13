#pragma once

#include "project_index.h"
#include "layers/tile_types.h"
#include "lz4.h"

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// One writer per project, with immutable blobs and an atomic index switch.
// CRC detects accidental corruption, not malicious substitution. No GC yet:
// unreferenced blobs must remain until recovery and undo ownership are designed.
namespace animation {
namespace fs = std::filesystem;
enum class CommitResult { NotCommitted, Committed, DurabilityUncertain };
namespace detail {
inline bool syncDirectory(const fs::path& path) {
    int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = ::fsync(fd) == 0;
    return ::close(fd) == 0 && ok;
}
inline bool writeAll(int fd, const std::uint8_t* data, std::size_t size) {
    while (size) {
        ssize_t n = ::write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data += n; size -= static_cast<std::size_t>(n);
    }
    return true;
}
inline bool readBounded(const fs::path& path, std::size_t max, std::vector<std::uint8_t>& out) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<std::uint64_t>(st.st_size) > max) { ::close(fd); return false; }
    std::vector<std::uint8_t> data(static_cast<std::size_t>(st.st_size));
    std::size_t pos = 0;
    while (pos < data.size()) {
        ssize_t n = ::read(fd, data.data() + pos, data.size() - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return false; }
        pos += static_cast<std::size_t>(n);
    }
    if (::close(fd) != 0) return false;
    out = std::move(data); return true;
}
inline bool validBlob(const std::vector<std::uint8_t>& bytes) {
    if (bytes.empty() || bytes.size() > kMaxCelBlobBytes) return false;
    std::vector<char> raw(TILE_BYTE_SIZE);
    return LZ4_decompress_safe(reinterpret_cast<const char*>(bytes.data()), raw.data(),
        static_cast<int>(bytes.size()), static_cast<int>(raw.size())) == static_cast<int>(raw.size());
}
inline fs::path blobPath(const fs::path& root, std::uint64_t id) {
    return root / "animation" / "blobs" / (std::to_string(id) + ".lz4");
}
inline bool validateBlobs(const fs::path& root, const ProjectIndex& index, bool sync = false) {
    std::unordered_set<std::uint64_t> seen;
    for (const auto& cel : index.cels) for (const auto& tile : cel.tiles) {
        if (!seen.insert(tile.blob).second) continue;
        std::vector<std::uint8_t> data;
        if (!readBounded(blobPath(root, tile.blob), kMaxCelBlobBytes, data) ||
            data.size() != tile.bytes || animationCrc32(data.data(), data.size()) != tile.checksum ||
            !validBlob(data)) return false;
        if (sync) {
            int fd = ::open(blobPath(root, tile.blob).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            if (fd < 0) return false;
            bool ok = ::fsync(fd) == 0;
            ok = (::close(fd) == 0) && ok;
            if (!ok) return false;
        }
    }
    return true;
}
}

// root must be an existing private project directory. Unknown format versions
// and corrupt or missing assets fail closed; output is unchanged on failure.
inline bool loadCelProject(const fs::path& root, ProjectIndex& out) {
    std::vector<std::uint8_t> bytes;
    ProjectIndex p;
    if (!detail::readBounded(root / "animation" / "index.bin", kMaxAnimationIndexBytes, bytes) ||
        !decodeProjectIndex(bytes, p) || !detail::validateBlobs(root, p)) return false;
    out = std::move(p); return true;
}

// Never overwrites an ID. A retry with identical bytes is safe. Failed or
// interrupted writes can leave unused blobs; no reference is published here.
inline bool putCelBlob(const fs::path& root, std::uint64_t id, const std::vector<std::uint8_t>& data) {
    if (!id || !detail::validBlob(data)) return false;
    std::error_code ec;
    if (!fs::is_directory(root, ec) || ec) return false;
    fs::create_directories(root / "animation" / "blobs", ec);
    if (ec || !detail::syncDirectory(root) || !detail::syncDirectory(root / "animation")) return false;
    auto path = detail::blobPath(root, id);
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        if (errno != EEXIST) return false;
        std::vector<std::uint8_t> existing;
        if (!detail::readBounded(path, kMaxCelBlobBytes, existing) || existing != data) return false;
        int existingFd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (existingFd < 0) return false;
        bool synced = ::fsync(existingFd) == 0;
        synced = (::close(existingFd) == 0) && synced;
        return synced && detail::syncDirectory(path.parent_path());
    }
    bool ok = detail::writeAll(fd, data.data(), data.size()) && ::fsync(fd) == 0;
    ok = (::close(fd) == 0) && ok;
    if (!ok) { ::unlink(path.c_str()); return false; }
    return detail::syncDirectory(path.parent_path());
}

// Index publication is the commit point. If the final directory fsync fails,
// callers must reopen/reconcile: the new index may already be visible.
inline CommitResult commitCelProject(const fs::path& root, const ProjectIndex& index) {
    std::vector<std::uint8_t> bytes;
    if (!encodeProjectIndex(index, bytes) || !detail::validateBlobs(root, index, true)) return CommitResult::NotCommitted;
    const auto dir = root / "animation";
    std::error_code ec;
    const auto existingStatus = fs::symlink_status(dir / "index.bin", ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return CommitResult::NotCommitted;
    if (existingStatus.type() != fs::file_type::not_found) {
        ProjectIndex previous;
        if (!loadCelProject(root, previous)) return CommitResult::NotCommitted;
    }
    ec.clear();
    if (!fs::is_directory(root, ec) || ec) return CommitResult::NotCommitted;
    fs::create_directories(dir / "blobs", ec);
    if (ec || !detail::syncDirectory(root) || !detail::syncDirectory(dir) ||
        !detail::syncDirectory(dir / "blobs")) return CommitResult::NotCommitted;
    std::string pattern = (dir / "index-XXXXXX").string();
    std::vector<char> filename(pattern.begin(), pattern.end()); filename.push_back('\0');
    int fd = ::mkstemp(filename.data());
    if (fd < 0) return CommitResult::NotCommitted;
    bool ok = detail::writeAll(fd, bytes.data(), bytes.size()) && ::fsync(fd) == 0;
    ok = (::close(fd) == 0) && ok;
    if (!ok || ::rename(filename.data(), (dir / "index.bin").c_str()) != 0) {
        ::unlink(filename.data()); return CommitResult::NotCommitted;
    }
    return detail::syncDirectory(dir) ? CommitResult::Committed : CommitResult::DurabilityUncertain;
}
} // namespace animation
