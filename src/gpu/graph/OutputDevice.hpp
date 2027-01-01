#pragma once
#include "Outputs.hpp"

namespace studio::gpu::outputs {

// Prepared off the record path. Query limits for the actual attachments used
// by this backend, including the source sampling and readback requirements.
Capabilities capabilities(VkPhysicalDevice,VkExtent2D fallback,uint32_t shaderWidth,
                          uint32_t cameraViews,uint32_t xrViews,uint32_t samples,
                          std::span<const Endpoint>);
void validate(VkPhysicalDevice,const Plan&);

} // namespace studio::gpu::outputs
