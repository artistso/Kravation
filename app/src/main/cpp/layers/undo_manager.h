#pragma once

#include "layers/tile_types.h"

#include <lz4.h>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

struct CompressedTileDelta {
    TileCoord coord{};
    bool existedBefore = false;
    bool existsAfter = false;
    uint32_t generation = 0;
    uint32_t slabIndex = 0;
    uint32_t slotIndex = 0;
    std::vector<char> beforeLz4;
    std::vector<char> afterLz4;
    std::vector<uint8_t> beforeRaw;
    std::vector<uint8_t> afterRaw;

    bool hasBeforeBytes() const { return !beforeLz4.empty() || !beforeRaw.empty(); }
    bool hasAfterBytes() const { return !afterLz4.empty() || !afterRaw.empty(); }
};

struct StrokeUndoCommand {
    uint32_t targetLayerId = 0;
    uint64_t serial = 0;
    bool ready = true;
    size_t reservedBytes = 0;
    std::vector<CompressedTileDelta> tileDeltas;

    size_t memoryFootprint() const {
        if (!ready) {
            return std::max(reservedBytes, sizeof(*this));
        }
        size_t total = sizeof(*this);
        for (const CompressedTileDelta& d : tileDeltas) {
            total += d.beforeLz4.capacity() + d.afterLz4.capacity();
            total += d.beforeRaw.capacity() + d.afterRaw.capacity();
        }
        return total;
    }
};

// LZ4 before/after tile ring. New strokes clear the redo branch.
// Oldest undo commands are evicted when the budget is exceeded.
class UndoRedoManager {
public:
    explicit UndoRedoManager(size_t maxBudgetBytes) : maxMemoryBudgetBytes_(std::max<size_t>(maxBudgetBytes, 1)) {}

    void setBudget(size_t maxBudgetBytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        maxMemoryBudgetBytes_ = std::max<size_t>(maxBudgetBytes, 1);
        evictLocked(0);
    }

    size_t budgetBytes() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return maxMemoryBudgetBytes_;
    }

    static std::vector<char> compressTileRaw(const void* rawRgba16fData) {
        if (rawRgba16fData == nullptr) {
            return {};
        }
        const int srcSize = static_cast<int>(TILE_BYTE_SIZE);
        const int maxDst = LZ4_compressBound(srcSize);
        if (maxDst <= 0) {
            return {};
        }
        std::vector<char> compressed(static_cast<size_t>(maxDst));
        const int compressedSize = LZ4_compress_fast(
            static_cast<const char*>(rawRgba16fData),
            compressed.data(),
            srcSize,
            maxDst,
            1
        );
        if (compressedSize <= 0) {
            return {};
        }
        compressed.resize(static_cast<size_t>(compressedSize));
        return compressed;
    }

    static bool decompressTileRaw(const std::vector<char>& compressed, void* outRawRgba16fData) {
        if (compressed.empty() || outRawRgba16fData == nullptr) {
            return false;
        }
        const int written = LZ4_decompress_safe(
            compressed.data(),
            static_cast<char*>(outRawRgba16fData),
            static_cast<int>(compressed.size()),
            static_cast<int>(TILE_BYTE_SIZE)
        );
        return written == static_cast<int>(TILE_BYTE_SIZE);
    }

    // Copies whichever payload is currently stored (raw until LZ4 finishes).
    static bool loadTileBytes(const std::vector<char>& lz4, const std::vector<uint8_t>& raw, void* out) {
        if (out == nullptr) {
            return false;
        }
        if (!raw.empty()) {
            if (raw.size() < TILE_BYTE_SIZE) {
                return false;
            }
            std::memcpy(out, raw.data(), TILE_BYTE_SIZE);
            return true;
        }
        return decompressTileRaw(lz4, out);
    }

    void pushCommand(StrokeUndoCommand cmd) {
        std::lock_guard<std::mutex> lock(mutex_);
        clearRedoLocked();
        if (cmd.serial == 0) {
            cmd.serial = ++nextSerial_;
        } else {
            nextSerial_ = std::max(nextSerial_, cmd.serial);
        }
        const size_t cmdSize = cmd.memoryFootprint();
        evictLocked(cmdSize);
        currentBytes_ += cmdSize;
        undoStack_.push_back(std::move(cmd));
        cv_.notify_all();
    }

    bool canUndo() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return !undoStack_.empty();
    }

    bool canRedo() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return !redoStack_.empty();
    }

    size_t undoCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return undoStack_.size();
    }

    size_t redoCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return redoStack_.size();
    }

    size_t currentBytes() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return currentBytes_;
    }

    // Single-threaded tests. The engine copies via copyBack() so the worker
    // can compress without racing a live pointer.
    StrokeUndoCommand* peekUndo() {
        std::lock_guard<std::mutex> lock(mutex_);
        return undoStack_.empty() ? nullptr : &undoStack_.back();
    }

    StrokeUndoCommand* peekRedo() {
        std::lock_guard<std::mutex> lock(mutex_);
        return redoStack_.empty() ? nullptr : &redoStack_.back();
    }

    bool backSerial(bool fromRedo, uint64_t& serial) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::deque<StrokeUndoCommand>& stack = fromRedo ? redoStack_ : undoStack_;
        if (stack.empty()) {
            return false;
        }
        serial = stack.back().serial;
        return true;
    }

    bool copyBack(bool fromRedo, StrokeUndoCommand& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::deque<StrokeUndoCommand>& stack = fromRedo ? redoStack_ : undoStack_;
        if (stack.empty() || !stack.back().ready) {
            return false;
        }
        out = stack.back();
        return true;
    }

    bool waitUntilReady(uint64_t serial) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [&] {
            return stopping_ || commandReadyLocked(serial);
        });
        return commandReadyLocked(serial);
    }

    // Appends readback payloads. `markReady` publishes the command to undo().
    // A missing serial means budget eviction already dropped it.
    bool appendReadback(uint64_t serial, std::vector<CompressedTileDelta> deltas, bool markReady) {
        std::lock_guard<std::mutex> lock(mutex_);
        StrokeUndoCommand* cmd = findSerialLocked(serial);
        if (cmd == nullptr) {
            cv_.notify_all();
            return false;
        }
        size_t oldFootprint = cmd->memoryFootprint();
        for (CompressedTileDelta& delta : deltas) {
            cmd->tileDeltas.push_back(std::move(delta));
        }
        if (markReady) {
            cmd->ready = true;
            cmd->reservedBytes = 0;
        }
        if (currentBytes_ >= oldFootprint) {
            currentBytes_ -= oldFootprint;
        } else {
            currentBytes_ = 0;
        }
        currentBytes_ += cmd->memoryFootprint();
        cv_.notify_all();
        return true;
    }

    bool copyBySerial(uint64_t serial, StrokeUndoCommand& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        StrokeUndoCommand* cmd = findSerialLocked(serial);
        if (cmd == nullptr) {
            return false;
        }
        out = *cmd;
        return true;
    }

    void markReady(uint64_t serial) {
        std::lock_guard<std::mutex> lock(mutex_);
        StrokeUndoCommand* cmd = findSerialLocked(serial);
        if (cmd != nullptr) {
            cmd->ready = true;
            cmd->reservedBytes = 0;
        }
        cv_.notify_all();
    }

    bool compressCommand(uint64_t serial) {
        std::lock_guard<std::mutex> lock(mutex_);
        StrokeUndoCommand* cmd = findSerialLocked(serial);
        if (cmd == nullptr) {
            return false;
        }
        size_t oldFootprint = cmd->memoryFootprint();
        for (CompressedTileDelta& delta : cmd->tileDeltas) {
            if (!delta.beforeRaw.empty()) {
                delta.beforeLz4 = compressTileRaw(delta.beforeRaw.data());
                delta.beforeRaw.clear();
                delta.beforeRaw.shrink_to_fit();
            }
            if (!delta.afterRaw.empty()) {
                delta.afterLz4 = compressTileRaw(delta.afterRaw.data());
                delta.afterRaw.clear();
                delta.afterRaw.shrink_to_fit();
            }
        }
        if (currentBytes_ >= oldFootprint) {
            currentBytes_ -= oldFootprint;
        } else {
            currentBytes_ = 0;
        }
        currentBytes_ += cmd->memoryFootprint();
        return true;
    }

    void commitUndoPop() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (undoStack_.empty()) return;
        redoStack_.push_back(std::move(undoStack_.back()));
        undoStack_.pop_back();
    }

    void commitRedoPop() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (redoStack_.empty()) return;
        undoStack_.push_back(std::move(redoStack_.back()));
        redoStack_.pop_back();
    }

    void eraseLayer(uint32_t layerId) {
        std::lock_guard<std::mutex> lock(mutex_);
        eraseLayerFrom(undoStack_, layerId);
        eraseLayerFrom(redoStack_, layerId);
        recomputeBytesLocked();
        cv_.notify_all();
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        undoStack_.clear();
        redoStack_.clear();
        currentBytes_ = 0;
        cv_.notify_all();
    }

    void stopWaiting() {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        cv_.notify_all();
    }

private:
    void clearRedoLocked() {
        for (const StrokeUndoCommand& cmd : redoStack_) {
            size_t bytes = cmd.memoryFootprint();
            if (currentBytes_ >= bytes) currentBytes_ -= bytes;
            else currentBytes_ = 0;
        }
        redoStack_.clear();
    }

    void evictLocked(size_t incomingBytes) {
        while (!undoStack_.empty() && (currentBytes_ + incomingBytes > maxMemoryBudgetBytes_)) {
            size_t bytes = undoStack_.front().memoryFootprint();
            if (currentBytes_ >= bytes) currentBytes_ -= bytes;
            else currentBytes_ = 0;
            undoStack_.pop_front();
        }
    }

    StrokeUndoCommand* findSerialLocked(uint64_t serial) {
        for (StrokeUndoCommand& cmd : undoStack_) {
            if (cmd.serial == serial) return &cmd;
        }
        for (StrokeUndoCommand& cmd : redoStack_) {
            if (cmd.serial == serial) return &cmd;
        }
        return nullptr;
    }

    bool commandReadyLocked(uint64_t serial) const {
        for (const StrokeUndoCommand& cmd : undoStack_) {
            if (cmd.serial == serial) return cmd.ready;
        }
        for (const StrokeUndoCommand& cmd : redoStack_) {
            if (cmd.serial == serial) return cmd.ready;
        }
        return false;
    }

    static void eraseLayerFrom(std::deque<StrokeUndoCommand>& stack, uint32_t layerId) {
        std::deque<StrokeUndoCommand> kept;
        for (StrokeUndoCommand& cmd : stack) {
            if (cmd.targetLayerId != layerId) {
                kept.push_back(std::move(cmd));
            }
        }
        stack.swap(kept);
    }

    void recomputeBytesLocked() {
        currentBytes_ = 0;
        for (const StrokeUndoCommand& cmd : undoStack_) currentBytes_ += cmd.memoryFootprint();
        for (const StrokeUndoCommand& cmd : redoStack_) currentBytes_ += cmd.memoryFootprint();
    }

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<StrokeUndoCommand> undoStack_;
    std::deque<StrokeUndoCommand> redoStack_;
    size_t currentBytes_ = 0;
    size_t maxMemoryBudgetBytes_ = 0;
    uint64_t nextSerial_ = 0;
    bool stopping_ = false;
};
