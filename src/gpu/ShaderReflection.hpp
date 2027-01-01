#pragma once
#include <spirv_reflect.h>
#include <vulkan/vulkan.h>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string_view>

namespace studio::gpu {
// Cold install path only. Keep SPIRV-Reflect out of public plan headers.
struct ShaderReflection final {
    SpvReflectShaderModule module{};
    explicit ShaderReflection(std::span<const uint32_t> words){
        if(spvReflectCreateShaderModule(words.size_bytes(),words.data(),&module)!=SPV_REFLECT_RESULT_SUCCESS)
            throw std::invalid_argument("Cannot reflect SPIR-V");
    }
    ShaderReflection(const ShaderReflection&)=delete;
    ShaderReflection& operator=(const ShaderReflection&)=delete;
    ~ShaderReflection(){spvReflectDestroyShaderModule(&module);}
    bool matches(std::string_view entry,VkShaderStageFlagBits stage)const{
        return module.entry_point_count==1&&module.entry_point_name&&entry==module.entry_point_name&&
            uint32_t(module.shader_stage)==uint32_t(stage);
    }
};
}
