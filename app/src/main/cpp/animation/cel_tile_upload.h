#pragma once

#include "project_index.h"
#include "layers/tile_types.h"

#include <cstddef>
#include <cstdint>

namespace animation {

// Contract for a future renderer adapter, NOT a Vulkan implementation. The
// current caller is synchronous and runs off the input/render thread. The sink
// must not expose a partially prepared cel. begin/stage/publish may fail, and
// abort must release only private staging resources, never the visible cel.
// A false publish must leave the visible cel unchanged. Implementations must
// arrange their own renderer-thread synchronization and GPU fence lifetime.
// No callback may re-enter or mutate the owning workspace.
struct CelUploadInfo {
    TrackId track = 0;
    Frame frame = 0;
    CelId cel = kBlankCel;
    std::uint32_t width = 0, height = 0;
    std::size_t tileCount = 0;
};

class CelTileUploadSink {
public:
    virtual ~CelTileUploadSink() = default;
    virtual bool begin(const CelUploadInfo& info) noexcept = 0;
    // Exactly TILE_BYTE_SIZE bytes of premultiplied linear RGBA16F. The pointer
    // is borrowed only for this call; the sink must copy before returning.
    virtual bool stage(std::uint32_t x, std::uint32_t y, const std::uint8_t* bytes, std::size_t size) noexcept = 0;
    // True means a complete, usable replacement has been installed, not merely
    // enqueued. Old resources may be reclaimed only when GPU use has finished.
    virtual bool publish() noexcept = 0;
    // Called even if begin returns false. Must tolerate an empty transaction.
    virtual void abort() noexcept = 0;
};

} // namespace animation
