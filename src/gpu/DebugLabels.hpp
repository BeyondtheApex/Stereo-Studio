#pragma once
#include <vulkan/vulkan.h>
#include <cstdint>
#include <type_traits>

namespace studio::gpu {
// Optional device commands of the instance extension. Never share dispatch
// pointers between logical devices or require a validation layer for captures.
struct DebugLabels {
    PFN_vkSetDebugUtilsObjectNameEXT setName{};
    PFN_vkCmdBeginDebugUtilsLabelEXT begin{};
    PFN_vkCmdEndDebugUtilsLabelEXT end{};

    void load(VkDevice device)noexcept{
        setName=reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(vkGetDeviceProcAddr(device,"vkSetDebugUtilsObjectNameEXT"));
        begin=reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(vkGetDeviceProcAddr(device,"vkCmdBeginDebugUtilsLabelEXT"));
        end=reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(vkGetDeviceProcAddr(device,"vkCmdEndDebugUtilsLabelEXT"));
    }
    template<class Handle>
    void name(VkDevice device,VkObjectType type,Handle handle,const char* text)const noexcept{
        if(!setName||!handle||!text||!*text)return;
        VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
        info.objectType=type;
        if constexpr(std::is_pointer_v<Handle>)info.objectHandle=reinterpret_cast<uintptr_t>(handle);
        else info.objectHandle=uint64_t(handle);
        info.pObjectName=text;
        (void)setName(device,&info);
    }
};
} // namespace studio::gpu
