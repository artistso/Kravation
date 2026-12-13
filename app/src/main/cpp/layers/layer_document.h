#pragma once

#include "layers/undo_manager.h"
#include "layers/vulkan_tile_pool.h"
#include "storage/document_serializer.h"

#include <vulkan/vulkan.h>

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

class VulkanContext;
struct SharedStrokeSurface;
struct AAssetManager;

// Sparse layer stack, LZ4 undo ring, and the stroke-commit / tile-composite
// submits. Public methods run on the GL thread except setAvailMem, which is
// serialized by the JNI engine mutex.
class LayerDocument {
public:
    LayerDocument();
    ~LayerDocument();

    void setAvailMem(uint64_t availMem);
    bool initialize(VulkanContext& vk, AAssetManager* assets);
    void shutdown();
    bool gpuReady() const { return gpuReady_; }

    void onCanvasResized(uint32_t width, uint32_t height);
    void invalidateFlattened();

    // Returns an exported sync FD for GLES, or -1 when nothing was submitted.
    int commitStroke(
        VulkanContext& vk,
        SharedStrokeSurface& stroke,
        SharedStrokeSurface& canvas,
        float minX,
        float minY,
        float maxX,
        float maxY,
        float masterOpacity,
        int eglFenceFd,
        int32_t visMinTx,
        int32_t visMinTy,
        int32_t visMaxTx,
        int32_t visMaxTy
    );

    // `eglFenceFd` is a native fence exported after GLES last sampled the canvas.
    // Ownership transfers to Vulkan on submit. Pass -1 when no GLES read is in flight.
    int compositeVisible(
        VulkanContext& vk,
        SharedStrokeSurface& canvas,
        int eglFenceFd,
        int32_t visMinTx,
        int32_t visMinTy,
        int32_t visMaxTx,
        int32_t visMaxTy
    );

    bool undo(VulkanContext& vk);
    bool redo(VulkanContext& vk);
    void forgetPixels();

    bool bindProject(const std::string& directory);
    bool needsRestore() const { return needsRestore_; }
    void restorePending(VulkanContext& vk);
    uint32_t boundCanvasWidth() const { return boundW_; }
    uint32_t boundCanvasHeight() const { return boundH_; }
    void flushPendingSaves(const uint8_t* thumbnail, size_t thumbnailBytes);
    void retireDocument(const uint8_t* thumbnail, size_t thumbnailBytes);
    bool exportArtdoc(const std::string& zipPath);
    bool exportPng(const std::string& pngPath);
    std::string manifestJson() const;
    std::vector<uint8_t> renderPreviewRgba(int edge) const;
    bool sampleLinear(float x, float y, float& r, float& g, float& b, float& a) const;
    void setErasing(bool erasing) { eraseStrokes_ = erasing; }
    bool erasing() const { return eraseStrokes_; }
    void backgroundLinear(float out[4]) const {
        out[0] = bgR_;
        out[1] = bgG_;
        out[2] = bgB_;
        out[3] = bgA_;
    }
    bool setTitle(const std::string& title);
    bool renameLayer(uint32_t id, const std::string& name);
    uint32_t duplicateLayer(VulkanContext& vk, uint32_t id);

    int packHistory() const;
    uint32_t generation() const { return generation_; }
    int copyLayers(int* out, int capacityInts) const;

    uint32_t addLayer();
    bool deleteLayer(uint32_t id);
    bool selectLayer(uint32_t id);
    bool moveLayer(uint32_t id, int hudDelta);
    bool setVisible(uint32_t id, bool visible);
    bool setAlphaLock(uint32_t id, bool locked);
    bool setClipping(uint32_t id, bool clipping);
    bool setOpacity(uint32_t id, float opacity);
    bool setBlendMode(uint32_t id, uint32_t mode);

private:
    struct Snap {
        TileCoord coord{};
        bool existedBefore = false;
        size_t beforeOff = static_cast<size_t>(-1);
        size_t afterOff = static_cast<size_t>(-1);
    };
    struct PlannedTile {
        TileCoord coord{};
        bool existedBefore = false;
        TileHandle handle{};
    };
    struct PruneRequest {
        uint32_t layerId = 0;
        TileCoord coord{};
        uint64_t serial = 0;
    };
    struct ReadbackJob {
        uint64_t serial = 0;
        uint32_t layerId = 0;
        VkFence fence = VK_NULL_HANDLE;
        const uint8_t* mapped = nullptr;
        std::vector<Snap> snaps;
        bool markReady = false;
    };
    struct GpuImage {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    bool createPipelines(AAssetManager* assets);
    bool createScratch(GpuImage& image, VkImageUsageFlags usage);
    void destroyImage(GpuImage& image);
    void beginGpu(VulkanContext& vk);
    void drainPrunes();
    void workerMain();
    void waitForWorkerIdle();
    void journalCommand(const StrokeUndoCommand& cmd, bool useAfter);
    void touchDocumentMeta();
    std::vector<LayerRecord> snapshotLayers() const;
    void applyBackground(const std::string& hex);
    void uploadDecodedTiles(VulkanContext& vk, const std::vector<std::pair<uint32_t, TileCoord>>& tiles);
    void enqueueReadback(ReadbackJob job);
    int submit(VulkanContext& vk, VkCommandBuffer cmd, int eglFenceFd, bool hasReadback, ReadbackJob job);
    SparseRasterLayer* selectedLayer();
    SparseRasterLayer* findLayer(uint32_t id);
    const SparseRasterLayer* findLayer(uint32_t id) const;
    int layerStorageIndex(uint32_t id) const;
    void freeLayerTiles(SparseRasterLayer& layer);
    bool recordComposite(
        VkCommandBuffer cmd,
        SharedStrokeSurface& canvas,
        int32_t visMinTx,
        int32_t visMinTy,
        int32_t visMaxTx,
        int32_t visMaxTy
    );
    bool applyCommand(VulkanContext& vk, const StrokeUndoCommand& cmd, bool useBefore);
    void transition(
        VkCommandBuffer cmd,
        GpuImage& image,
        VkImageLayout next,
        VkAccessFlags srcAccess,
        VkAccessFlags dstAccess,
        VkPipelineStageFlags srcStage,
        VkPipelineStageFlags dstStage
    );
    VkDescriptorSet allocateSet(VkDescriptorSetLayout layout);

    VulkanContext* vk_ = nullptr;
    VulkanTilePool pool_;
    UndoRedoManager undo_;
    DocumentSerializer store_;
    uint32_t boundW_ = 0;
    uint32_t boundH_ = 0;
    uint32_t maxLayers_ = static_cast<uint32_t>(kMaxDocumentLayers);
    float bgR_ = kPaperR;
    float bgG_ = kPaperG;
    float bgB_ = kPaperB;
    float bgA_ = kPaperA;
    bool needsRestore_ = false;
    bool eraseStrokes_ = false;
    bool workerBusy_ = false;
    std::vector<SparseRasterLayer> layers_;
    size_t selected_ = 0;
    uint32_t nextLayerId_ = 1;
    uint32_t generation_ = 1;
    uint32_t canvasW_ = 0;
    uint32_t canvasH_ = 0;
    uint64_t nextSerial_ = 1;
    bool gpuReady_ = false;
    bool useBindless_ = false;
    RamBudgets budgets_{};

    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkSemaphore doneSem_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout commitLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout commitPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline commitPipe_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout bindlessLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout bindlessPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline bindlessPipe_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout fallbackLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout fallbackPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline fallbackPipe_ = VK_NULL_HANDLE;

    GpuImage scratch_;
    GpuImage clip_;
    VkBuffer blobBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory blobMemory_ = VK_NULL_HANDLE;
    void* blobMapped_ = nullptr;
    VkBuffer stagingBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory_ = VK_NULL_HANDLE;
    uint8_t* stagingMapped_ = nullptr;
    static constexpr uint32_t kMaxSnapshots = 48;
    static constexpr uint32_t kMaxBlobs = 96;

    std::unordered_set<TileCoord, TileCoordHash> flattened_;
    bool submitted_ = false;
    bool readbackActive_ = false;
    bool copyDone_ = true;

    std::mutex queueMu_;
    std::condition_variable queueCv_;
    std::condition_variable idleCv_;
    std::mutex inflightMu_;
    std::condition_variable inflightCv_;
    std::vector<ReadbackJob> jobs_;
    std::vector<PruneRequest> prunes_;
    bool stopping_ = false;
    std::thread worker_;
};
