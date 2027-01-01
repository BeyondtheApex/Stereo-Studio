#pragma once
#include "Result.hpp"
#include <cstddef>
#include <cstdint>
#include <span>

namespace studio::gpu {
// A module only needs to outlive the Vulkan create call. Its caller keeps
// the entry name alive through that call, including when linking ray groups.
class ShaderStage {
    VkDevice device;
public:
    VkPipelineShaderStageCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    ShaderStage(VkDevice vk,VkShaderStageFlagBits stage,std::span<const uint32_t> words,const char* entry)
        :device(vk){
        VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        module.codeSize=words.size_bytes();
        module.pCode=words.data();
        STUDIO_VK(vkCreateShaderModule(vk,&module,nullptr,&info.module));
        info.stage=stage;
        info.pName=entry;
    }
    ShaderStage(const ShaderStage&)=delete;
    ShaderStage& operator=(const ShaderStage&)=delete;
    ~ShaderStage(){vkDestroyShaderModule(device,info.module,nullptr);}
};

// Shared by render plans, typed GPU jobs and the optional solver. Takes a
// raw device so a provider need not link the renderer or own a second Device.
// Type checks and device budgets belong to the caller, before allocation.
class PipelineState {
protected:
    VkPipeline handle{};
public:
    const VkDevice vk;
    VkDescriptorSetLayout descriptors{};
    VkPipelineLayout layout{};
    VkPipelineBindPoint bindPoint{};
    explicit PipelineState(VkDevice device):vk(device){}
    PipelineState(const PipelineState&)=delete;
    PipelineState& operator=(const PipelineState&)=delete;
    ~PipelineState(){
        if(handle)vkDestroyPipeline(vk,handle,nullptr);
        if(layout)vkDestroyPipelineLayout(vk,layout,nullptr);
        if(descriptors)vkDestroyDescriptorSetLayout(vk,descriptors,nullptr);
    }
    void createLayout(std::span<const VkDescriptorSetLayoutBinding> bindings,VkPushConstantRange push,
                      std::span<const VkDescriptorBindingFlags> flags={}){
        if(!flags.empty()&&flags.size()!=bindings.size())throw std::invalid_argument("Descriptor binding flags");
        if(layout||descriptors)throw std::logic_error("Pipeline layout already initialized");
        if(!bindings.empty()){
            VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            set.bindingCount=uint32_t(bindings.size());
            set.pBindings=bindings.data();
            VkDescriptorSetLayoutSupport supported{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
            VkDescriptorSetLayoutBindingFlagsCreateInfo options{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
            VkDescriptorSetVariableDescriptorCountLayoutSupport variable{
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_LAYOUT_SUPPORT};
            uint32_t capacity=0;
            if(!flags.empty()){
                options.bindingCount=set.bindingCount;
                options.pBindingFlags=flags.data();
                set.pNext=&options;
                for(size_t i=0;i<flags.size();i++){
                    if(flags[i]&VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT)
                        set.flags|=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
                    if(flags[i]&VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT){
                        capacity=bindings[i].descriptorCount;
                        supported.pNext=&variable;
                    }
                }
            }
            vkGetDescriptorSetLayoutSupport(vk,&set,&supported);
            if(!supported.supported||capacity>variable.maxVariableDescriptorCount)
                throw std::invalid_argument("Unsupported descriptor layout");
            VkDescriptorSetLayout selected{};
            STUDIO_VK(vkCreateDescriptorSetLayout(vk,&set,nullptr,&selected));
            descriptors=selected;
        }
        VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        info.setLayoutCount=descriptors?1:0;
        info.pSetLayouts=&descriptors;
        info.pushConstantRangeCount=push.size?1:0;
        info.pPushConstantRanges=&push;
        VkPipelineLayout selected{};
        STUDIO_VK(vkCreatePipelineLayout(vk,&info,nullptr,&selected));
        layout=selected;
    }
    void createCompute(std::span<const uint32_t> words,const char* entry,VkPipelineCache cache={}){
        if(!layout||handle)throw std::logic_error("Expected a new compute pipeline layout");
        ShaderStage shader(vk,VK_SHADER_STAGE_COMPUTE_BIT,words,entry);
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.layout=layout;
        info.stage=shader.info;
        bindPoint=VK_PIPELINE_BIND_POINT_COMPUTE;
        STUDIO_VK(vkCreateComputePipelines(vk,cache,1,&info,nullptr,&handle));
    }
    void parameters(VkCommandBuffer cmd,VkDescriptorSet set,VkShaderStageFlags stages,
                    std::span<const std::byte> data)const{
        if(set)vkCmdBindDescriptorSets(cmd,bindPoint,layout,0,1,&set,0,nullptr);
        if(!data.empty())vkCmdPushConstants(cmd,layout,stages,0,uint32_t(data.size()),data.data());
    }
    void start(VkCommandBuffer cmd,VkDescriptorSet set,VkShaderStageFlags stages,
               std::span<const std::byte> data,VkPipeline borrowed={})const{
        // A traced pipeline is kept alive by the graph with its shader table.
        vkCmdBindPipeline(cmd,bindPoint,borrowed?borrowed:handle);
        parameters(cmd,set,stages,data);
    }
};
}
