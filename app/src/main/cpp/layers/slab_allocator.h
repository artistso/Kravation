#pragma once

#include "layers/tile_types.h"

#include <cstdint>
#include <vector>

// Free-list suballocator for 64 MB slabs of 128 tile slots.
// VulkanTilePool binds a VkDeviceMemory slab behind the same slot indices.
struct SlabSlot {
    uint32_t slabIndex = 0;
    uint32_t slotIndex = 0;
    uint32_t generation = 0;
    bool valid = false;
};

class SlabSlotAllocator {
public:
    SlabSlotAllocator(uint32_t slotsPerSlab = TILES_PER_SLAB, uint32_t maxSlabs = 1)
        : slotsPerSlab_(std::max(1u, slotsPerSlab)), maxSlabs_(std::max(1u, maxSlabs)) {}

    void setMaxSlabs(uint32_t maxSlabs) { maxSlabs_ = std::max(1u, maxSlabs); }
    uint32_t maxSlabs() const { return maxSlabs_; }
    uint32_t slabCount() const { return static_cast<uint32_t>(slabs_.size()); }
    uint32_t liveTiles() const { return live_; }
    uint32_t slotsPerSlab() const { return slotsPerSlab_; }

    SlabSlot allocate() {
        for (uint32_t s = 0; s < slabs_.size(); ++s) {
            if (!slabs_[s].freeSlots.empty()) {
                return take(s);
            }
        }
        if (slabs_.size() >= maxSlabs_) {
            return {};
        }
        Slab fresh;
        fresh.freeSlots.reserve(slotsPerSlab_);
        for (uint32_t i = slotsPerSlab_; i > 0; --i) {
            fresh.freeSlots.push_back(i - 1u);
        }
        fresh.meta.assign(slotsPerSlab_, SlotMeta{});
        slabs_.push_back(std::move(fresh));
        return take(static_cast<uint32_t>(slabs_.size() - 1u));
    }

    void noteUse(const SlabSlot& slot, uint64_t serial) {
        SlotMeta* meta = findLive(slot);
        if (meta != nullptr) {
            meta->serial = serial;
        }
    }

    bool matchesSerial(const SlabSlot& slot, uint64_t serial) const {
        if (!slot.valid || slot.slabIndex >= slabs_.size()) {
            return false;
        }
        const Slab& slab = slabs_[slot.slabIndex];
        if (slot.slotIndex >= slab.meta.size()) {
            return false;
        }
        const SlotMeta& meta = slab.meta[slot.slotIndex];
        return meta.live && meta.generation == slot.generation && meta.serial == serial;
    }

    bool free(const SlabSlot& slot) {
        SlotMeta* meta = findLive(slot);
        if (meta == nullptr) {
            return false;
        }
        release(slot.slabIndex, slot.slotIndex, meta);
        return true;
    }

    // Empty-tile prune. A newer stroke that noteUse'd the slot keeps it.
    bool freeIfSerial(const SlabSlot& slot, uint64_t serial) {
        SlotMeta* meta = findLive(slot);
        if (meta == nullptr || meta->serial != serial) {
            return false;
        }
        release(slot.slabIndex, slot.slotIndex, meta);
        return true;
    }

    void destroyAll() {
        slabs_.clear();
        live_ = 0;
    }

private:
    struct SlotMeta {
        bool live = false;
        uint32_t generation = 0;
        uint64_t serial = 0;
    };
    struct Slab {
        std::vector<uint32_t> freeSlots;
        std::vector<SlotMeta> meta;
    };

    SlabSlot take(uint32_t slabIndex) {
        Slab& slab = slabs_[slabIndex];
        uint32_t slotIndex = slab.freeSlots.back();
        slab.freeSlots.pop_back();
        SlotMeta& meta = slab.meta[slotIndex];
        meta.live = true;
        meta.generation = ++nextGeneration_;
        meta.serial = 0;
        ++live_;
        SlabSlot out;
        out.slabIndex = slabIndex;
        out.slotIndex = slotIndex;
        out.generation = meta.generation;
        out.valid = true;
        return out;
    }

    SlotMeta* findLive(const SlabSlot& slot) {
        if (!slot.valid || slot.slabIndex >= slabs_.size()) {
            return nullptr;
        }
        Slab& slab = slabs_[slot.slabIndex];
        if (slot.slotIndex >= slab.meta.size()) {
            return nullptr;
        }
        SlotMeta& meta = slab.meta[slot.slotIndex];
        if (!meta.live || meta.generation != slot.generation) {
            return nullptr;
        }
        return &meta;
    }

    void release(uint32_t slabIndex, uint32_t slotIndex, SlotMeta* meta) {
        meta->live = false;
        meta->serial = 0;
        slabs_[slabIndex].freeSlots.push_back(slotIndex);
        if (live_ > 0) {
            --live_;
        }
    }

    uint32_t slotsPerSlab_;
    uint32_t maxSlabs_;
    uint32_t live_ = 0;
    uint32_t nextGeneration_ = 0;
    std::vector<Slab> slabs_;
};
