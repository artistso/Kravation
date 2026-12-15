#include "layers/fallback_composite_commands.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <type_traits>
#include <vector>

template<class T> T handle(std::uintptr_t n) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(n);
    else return static_cast<T>(n);
}
static std::vector<int> calls;
static FallbackCompositePush pushCaptured{};
extern "C" {
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer cmd, VkPipelineBindPoint bind, VkPipeline pipeline) {
    assert(cmd == handle<VkCommandBuffer>(1) && bind == VK_PIPELINE_BIND_POINT_COMPUTE && pipeline == handle<VkPipeline>(2));
    calls.push_back(1);
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer cmd, VkPipelineBindPoint bind, VkPipelineLayout layout,
    uint32_t first, uint32_t count, const VkDescriptorSet* sets, uint32_t dynamicCount, const uint32_t*) {
    assert(cmd == handle<VkCommandBuffer>(1) && bind == VK_PIPELINE_BIND_POINT_COMPUTE && layout == handle<VkPipelineLayout>(3));
    assert(first == 0 && count == 1 && sets[0] == handle<VkDescriptorSet>(4) && dynamicCount == 0); calls.push_back(2);
}
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cmd, VkPipelineLayout layout, VkShaderStageFlags stage,
    uint32_t offset, uint32_t size, const void* data) {
    assert(cmd == handle<VkCommandBuffer>(1) && layout == handle<VkPipelineLayout>(3));
    assert(stage == VK_SHADER_STAGE_COMPUTE_BIT && offset == 0 && size == sizeof(pushCaptured));
    std::memcpy(&pushCaptured, data, size); calls.push_back(3);
}
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer cmd, uint32_t x, uint32_t y, uint32_t z) {
    assert(cmd == handle<VkCommandBuffer>(1) && x == 16 && y == 16 && z == 1); calls.push_back(4);
}
}
int main() {
    const FallbackCompositePush push{8, .37f, 1, 1};
    recordFallbackComposite(handle<VkCommandBuffer>(1), handle<VkPipeline>(2), handle<VkPipelineLayout>(3),
                            handle<VkDescriptorSet>(4), push);
    assert((calls == std::vector<int>{1, 2, 3, 4}));
    assert(pushCaptured.blendMode == 8 && pushCaptured.opacity == .37f &&
           pushCaptured.isClippingMask == 1 && pushCaptured.hasMask == 1);
    std::cout << "fallback composite command tests passed\n";
}
