#pragma once
#include <vulkan/vulkan.h>
#include <stdexcept>
#include <string>

namespace studio {
inline void checkResult(VkResult r,const char* operation){
    if(r!=VK_SUCCESS) throw std::runtime_error(std::string(operation)+" returned VkResult "+std::to_string(int(r)));
}
#define STUDIO_VK(expr) ::studio::checkResult((expr),#expr)
}
