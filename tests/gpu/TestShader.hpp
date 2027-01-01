#pragma once
#include "gpu/Device.hpp"
#include "core/Path.hpp"
#include <filesystem>
#include <fstream>

namespace studio::gpu::test {
// Low-level Vulkan fixtures compile a fixed file in CMake. Production
// programs are always admitted through a reflected, verified package.
inline VkShaderModule fixtureShader(Device& device,const std::filesystem::path& path){
    std::ifstream file(path,std::ios::binary|std::ios::ate);
    auto n=file.tellg();ensure(n>0&&n<64000000&&n%4==0,"Invalid SPIR-V: "+pathText(path));
    std::vector<uint32_t> code(size_t(n)/4);file.seekg(0);file.read(reinterpret_cast<char*>(code.data()),n);
    ensure(bool(file)&&code[0]==0x07230203,"Unreadable shader: "+pathText(path));
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize=size_t(n);ci.pCode=code.data();
    VkShaderModule result{};STUDIO_VK(vkCreateShaderModule(device.dev,&ci,nullptr,&result));
    return result;
}
} // namespace studio::gpu::test
