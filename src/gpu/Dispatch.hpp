#pragma once
#include <vulkan/vulkan.h>
#include <array>
#include <cstdint>

namespace studio::gpu {
// Counts and indirect offsets have already been validated by the caller.
// Indirect buffers point to the output of the graph's bounds-checking pass.
struct DispatchGroups {
    std::array<uint32_t,3> groups{};
    void record(VkCommandBuffer cmd)const{
        vkCmdDispatch(cmd,groups[0],groups[1],groups[2]);
    }
    static void indirect(VkCommandBuffer cmd,VkBuffer buffer,VkDeviceSize offset){
        vkCmdDispatchIndirect(cmd,buffer,offset);
    }
};
}
