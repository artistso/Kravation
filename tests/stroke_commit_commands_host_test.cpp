#include "layers/stroke_commit_commands.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <type_traits>
#include <vector>

template<class T> T handle(std::uintptr_t n) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(n);
    else return static_cast<T>(n);
}
static std::vector<int> calls;
static StrokeCommitPush captured{};
static VkPipeline lastPipeline{};
static VkPipelineLayout lastLayout{};
static VkDescriptorSet lastSet{};
extern "C" {
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint bind, VkPipeline pipe) {
    assert(bind == VK_PIPELINE_BIND_POINT_COMPUTE); lastPipeline = pipe; calls.push_back(1);
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint bind, VkPipelineLayout layout,
    uint32_t first, uint32_t count, const VkDescriptorSet* sets, uint32_t dynamicCount, const uint32_t*) {
    assert(bind == VK_PIPELINE_BIND_POINT_COMPUTE && first == 0 && count == 1 && dynamicCount == 0);
    lastLayout = layout; lastSet = sets[0]; calls.push_back(2);
}
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer, VkPipelineLayout layout, VkShaderStageFlags stage,
    uint32_t offset, uint32_t size, const void* data) {
    assert(layout == lastLayout && stage == VK_SHADER_STAGE_COMPUTE_BIT && offset == 0 && size == sizeof(captured));
    std::memcpy(&captured, data, size); calls.push_back(3);
}
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer, uint32_t x, uint32_t y, uint32_t z) {
    assert(x == 32 && y == 32 && z == 1); calls.push_back(4);
}
}
int main() {
    const auto cmd = handle<VkCommandBuffer>(1); const auto pipeline = handle<VkPipeline>(2);
    const auto layout = handle<VkPipelineLayout>(3); const auto set = handle<VkDescriptorSet>(4);
    StrokeCommitPush push{256, 256, 300, 300, 1, .25f, 1};
    assert(recordStrokeCommit(cmd, pipeline, layout, set, push));
    assert((calls == std::vector<int>{1, 2, 3, 4}));
    assert(lastPipeline == pipeline && lastLayout == layout && lastSet == set);
    assert(captured.originX == 256 && captured.originY == 256 && captured.canvasWidth == 300 &&
           captured.canvasHeight == 300 && captured.alphaLock == 1 && captured.opacity == .25f && captured.eraser == 1);
    calls.clear();
    auto invalid = [&](const StrokeCommitPush& p) { assert(!recordStrokeCommit(cmd, pipeline, layout, set, p) && calls.empty()); };
    auto p = push; p.canvasWidth = 0; invalid(p);
    p = push; p.canvasHeight = -1; invalid(p);
    p = push; p.originX = -1; invalid(p);
    p = push; p.originY = p.canvasHeight; invalid(p);
    p = push; p.alphaLock = 2; invalid(p);
    p = push; p.eraser = 2; invalid(p);
    p = push; p.opacity = std::numeric_limits<float>::quiet_NaN(); invalid(p);
    p = push; p.opacity = std::numeric_limits<float>::infinity(); invalid(p);
    p = push; p.opacity = -0.01f; invalid(p);
    p = push; p.opacity = 1.01f; invalid(p);
    assert(!recordStrokeCommit(VK_NULL_HANDLE, pipeline, layout, set, push));
    assert(!recordStrokeCommit(cmd, VK_NULL_HANDLE, layout, set, push));
    assert(!recordStrokeCommit(cmd, pipeline, VK_NULL_HANDLE, set, push));
    assert(!recordStrokeCommit(cmd, pipeline, layout, VK_NULL_HANDLE, push));
    assert(calls.empty());
    std::cout << "stroke commit command tests passed\n";
}
