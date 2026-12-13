#pragma once

#include "sequence.h"
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Experimental, versioned metadata format for sparse immutable cel tile blobs.
// Coordinates are canvas tile coordinates; several cels may share one blob.
// This is not yet wired to painting, playback or a project writer.
namespace animation {
constexpr std::size_t kMaxAnimationIndexBytes = 8u << 20;
constexpr std::size_t kMaxAnimationCels = 100'000;
constexpr std::size_t kMaxAnimationTiles = 200'000;
constexpr std::size_t kMaxAnimationSpans = 200'000;
constexpr std::uint32_t kMaxCelBlobBytes = 2u << 20;

struct CelTileRef {
    std::uint32_t x = 0, y = 0;
    std::uint64_t blob = 0;
    std::uint32_t bytes = 0, checksum = 0;
};
struct StoredCel { CelId id = 0; std::vector<CelTileRef> tiles; };
struct StoredTrack { TrackId id = 0; std::string name; std::vector<Exposure> exposures; };
struct ProjectIndex {
    SequenceSettings settings;
    std::uint32_t width = 0, height = 0;
    std::vector<StoredCel> cels;
    std::vector<StoredTrack> tracks;
};

inline std::uint32_t animationCrc32(const void* data, std::size_t size) {
    auto p = static_cast<const std::uint8_t*>(data);
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= p[i];
        for (int j = 0; j < 8; ++j) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

inline bool validProjectIndex(const ProjectIndex& p) {
    if (!validSettings(p.settings) || p.width == 0 || p.height == 0 ||
        p.width > 16384 || p.height > 16384 || p.cels.size() > kMaxAnimationCels ||
        p.tracks.size() > Sequence::kMaxTracks) return false;
    std::unordered_set<CelId> celIds;
    std::unordered_set<TrackId> trackIds;
    std::unordered_map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t>> blobs;
    std::size_t tiles = 0, spans = 0;
    for (const auto& cel : p.cels) {
        if (!cel.id || !celIds.insert(cel.id).second || cel.tiles.size() > kMaxAnimationTiles - tiles) return false;
        tiles += cel.tiles.size();
        std::unordered_set<std::uint64_t> coordinates;
        for (const auto& t : cel.tiles) {
            if (t.x >= (p.width + 255) / 256 || t.y >= (p.height + 255) / 256 ||
                !t.blob || !t.bytes || t.bytes > kMaxCelBlobBytes ||
                !coordinates.insert((std::uint64_t(t.x) << 32) | t.y).second) return false;
            auto [it, inserted] = blobs.emplace(t.blob, std::make_pair(t.bytes, t.checksum));
            if (!inserted && it->second != std::make_pair(t.bytes, t.checksum)) return false;
        }
    }
    for (const auto& track : p.tracks) {
        if (!track.id || !trackIds.insert(track.id).second || track.name.empty() || track.name.size() > 128 ||
            track.name.find('\0') != std::string::npos || track.exposures.size() > kMaxAnimationSpans - spans) return false;
        spans += track.exposures.size();
        Frame previousEnd = 0;
        CelId previousCel = kBlankCel;
        for (const auto& e : track.exposures) {
            if (e.start < previousEnd || e.end <= e.start || e.end > p.settings.frameCount ||
                !celIds.count(e.cel) || (e.start == previousEnd && e.cel == previousCel)) return false;
            previousEnd = e.end;
            previousCel = e.cel;
        }
    }
    return true;
}

namespace detail {
struct IndexWriter {
    std::vector<std::uint8_t> data;
    void u32(std::uint32_t n) { for (int i = 0; i < 4; ++i) data.push_back(static_cast<std::uint8_t>(n >> (i * 8))); }
    void u64(std::uint64_t n) { for (int i = 0; i < 8; ++i) data.push_back(static_cast<std::uint8_t>(n >> (i * 8))); }
};
struct IndexReader {
    const std::uint8_t* data; std::size_t size, pos = 0; bool ok = true;
    std::uint32_t u32() { std::uint32_t n = 0; if (size - pos < 4) { ok = false; return 0; }
        for (int i = 0; i < 4; ++i) { n |= std::uint32_t(data[pos++]) << (i * 8); } return n; }
    std::uint64_t u64() { std::uint64_t n = 0; if (size - pos < 8) { ok = false; return 0; }
        for (int i = 0; i < 8; ++i) { n |= std::uint64_t(data[pos++]) << (i * 8); } return n; }
};
}

inline bool encodeProjectIndex(const ProjectIndex& index, std::vector<std::uint8_t>& out) {
    if (!validProjectIndex(index)) return false;
    detail::IndexWriter w;
    const char magic[] = "KRANIM01";
    w.data.insert(w.data.end(), magic, magic + 8);
    w.u64(static_cast<std::uint64_t>(index.settings.frameCount));
    w.u32(index.settings.fpsNumerator); w.u32(index.settings.fpsDenominator);
    w.u32(index.width); w.u32(index.height);
    w.u32(static_cast<std::uint32_t>(index.cels.size())); w.u32(static_cast<std::uint32_t>(index.tracks.size()));
    for (const auto& cel : index.cels) {
        w.u64(cel.id); w.u32(static_cast<std::uint32_t>(cel.tiles.size()));
        for (const auto& t : cel.tiles) { w.u32(t.x); w.u32(t.y); w.u64(t.blob); w.u32(t.bytes); w.u32(t.checksum); }
    }
    for (const auto& track : index.tracks) {
        w.u64(track.id); w.u32(static_cast<std::uint32_t>(track.name.size()));
        w.data.insert(w.data.end(), track.name.begin(), track.name.end());
        w.u32(static_cast<std::uint32_t>(track.exposures.size()));
        for (const auto& e : track.exposures) { w.u64(e.start); w.u64(e.end); w.u64(e.cel); }
    }
    if (w.data.size() > kMaxAnimationIndexBytes - 4) return false;
    w.u32(animationCrc32(w.data.data(), w.data.size()));
    out = std::move(w.data);
    return true;
}

inline bool decodeProjectIndex(const std::vector<std::uint8_t>& bytes, ProjectIndex& out) {
    if (bytes.size() < 44 || bytes.size() > kMaxAnimationIndexBytes || std::memcmp(bytes.data(), "KRANIM01", 8) != 0) return false;
    const auto length = bytes.size();
    detail::IndexReader checksum{bytes.data() + length - 4, 4};
    if (checksum.u32() != animationCrc32(bytes.data(), length - 4)) return false;
    detail::IndexReader r{bytes.data(), length - 4, 8};
    ProjectIndex p;
    auto frames = r.u64();
    if (frames > static_cast<std::uint64_t>(std::numeric_limits<Frame>::max())) return false;
    p.settings.frameCount = static_cast<Frame>(frames);
    p.settings.fpsNumerator = r.u32(); p.settings.fpsDenominator = r.u32();
    p.width = r.u32(); p.height = r.u32();
    auto cels = r.u32(), tracks = r.u32();
    if (!r.ok || cels > kMaxAnimationCels || tracks > Sequence::kMaxTracks) return false;
    std::size_t totalTiles = 0, totalSpans = 0;
    for (std::uint32_t i = 0; i < cels; ++i) {
        StoredCel c; c.id = r.u64(); auto count = r.u32();
        if (!r.ok || count > kMaxAnimationTiles - totalTiles || count > (r.size - r.pos) / 24) return false;
        totalTiles += count;
        for (std::uint32_t j = 0; j < count; ++j) {
            CelTileRef t; t.x = r.u32(); t.y = r.u32(); t.blob = r.u64(); t.bytes = r.u32(); t.checksum = r.u32(); c.tiles.push_back(t);
        }
        p.cels.push_back(std::move(c));
    }
    for (std::uint32_t i = 0; i < tracks; ++i) {
        StoredTrack t; t.id = r.u64(); auto nameSize = r.u32();
        if (!r.ok || !nameSize || nameSize > 128 || nameSize > r.size - r.pos) return false;
        t.name.assign(reinterpret_cast<const char*>(r.data + r.pos), nameSize); r.pos += nameSize;
        auto count = r.u32();
        if (!r.ok || count > kMaxAnimationSpans - totalSpans || count > (r.size - r.pos) / 24) return false;
        totalSpans += count;
        for (std::uint32_t j = 0; j < count; ++j) {
            auto start = r.u64(), end = r.u64(), cel = r.u64();
            if (start > static_cast<std::uint64_t>(std::numeric_limits<Frame>::max()) ||
                end > static_cast<std::uint64_t>(std::numeric_limits<Frame>::max())) return false;
            t.exposures.push_back({static_cast<Frame>(start), static_cast<Frame>(end), cel});
        }
        p.tracks.push_back(std::move(t));
    }
    if (!r.ok || r.pos != r.size || !validProjectIndex(p)) return false;
    out = std::move(p); return true;
}
} // namespace animation
