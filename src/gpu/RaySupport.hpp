#pragma once
#include <vulkan/vulkan.h>
namespace studio::gpu {
// Query and trace are independent opt-ins. Both require the acceleration
// structure functions and buffer device addresses on this device.
struct RaySupport {
    VkDevice device{};
    bool queries{};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR limits{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    PFN_vkCreateAccelerationStructureKHR create{};
    PFN_vkDestroyAccelerationStructureKHR destroy{};
    PFN_vkGetAccelerationStructureBuildSizesKHR sizes{};
    PFN_vkCmdBuildAccelerationStructuresKHR build{};
    PFN_vkCmdWriteAccelerationStructuresPropertiesKHR writeProperties{};
    PFN_vkCmdCopyAccelerationStructureKHR copy{};
    PFN_vkGetAccelerationStructureDeviceAddressKHR address{};
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR traceLimits{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR};
    PFN_vkCreateRayTracingPipelinesKHR pipelines{};
    PFN_vkGetRayTracingShaderGroupHandlesKHR handles{};
    PFN_vkGetRayTracingShaderGroupStackSizeKHR stackSize{};
    PFN_vkCmdSetRayTracingPipelineStackSizeKHR setStack{};
    PFN_vkCmdTraceRaysKHR trace{};
    PFN_vkCmdTraceRaysIndirectKHR indirect{};
};
}
