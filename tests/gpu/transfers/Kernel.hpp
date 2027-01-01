#pragma once
#include "Capabilities.hpp"

namespace transfer {
struct Kernel {
    Device& d;
    VkDescriptorSetLayout setLayout{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkShaderModule shader{};
    explicit Kernel(Device& device):d(device){}
    void prepare(VkImageView view){
        constexpr uint32_t code[]{
#include "studyProcessImage.inc"
        };
        VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        module.codeSize=sizeof(code);
        module.pCode=code;
        STUDIO_VK(vkCreateShaderModule(d.dev,&module,nullptr,&shader));
        constexpr auto type=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        VkDescriptorSetLayoutBinding binding{0,type,1,VK_SHADER_STAGE_COMPUTE_BIT};
        VkDescriptorSetLayoutCreateInfo desc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        desc.bindingCount=1;
        desc.pBindings=&binding;
        STUDIO_VK(vkCreateDescriptorSetLayout(d.dev,&desc,nullptr,&setLayout));
        VkDescriptorPoolSize size{type,1};
        VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        info.maxSets=info.poolSizeCount=1;
        info.pPoolSizes=&size;
        STUDIO_VK(vkCreateDescriptorPool(d.dev,&info,nullptr,&pool));
        VkDescriptorSetAllocateInfo slot{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        slot.descriptorPool=pool;
        slot.descriptorSetCount=1;
        slot.pSetLayouts=&setLayout;
        STUDIO_VK(vkAllocateDescriptorSets(d.dev,&slot,&set));
        VkDescriptorImageInfo image{{},view,general};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet=set;
        write.descriptorCount=1;
        write.descriptorType=type;
        write.pImageInfo=&image;
        vkUpdateDescriptorSets(d.dev,1,&write,0,nullptr);

        VkPipelineLayoutCreateInfo pipelineLayout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pipelineLayout.setLayoutCount=1;
        pipelineLayout.pSetLayouts=&setLayout;
        STUDIO_VK(vkCreatePipelineLayout(d.dev,&pipelineLayout,nullptr,&layout));
        VkComputePipelineCreateInfo build{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        build.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        build.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;
        build.stage.module=shader;
        build.stage.pName="processImage";
        build.layout=layout;
        STUDIO_VK(vkCreateComputePipelines(d.dev,{},1,&build,nullptr,&pipeline));
    }
    void record(VkCommandBuffer cmd,VkExtent3D size)const{
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
        vkCmdDispatch(cmd,(size.width+7)/8,(size.height+7)/8,1);
    }
    ~Kernel(){
        vkDestroyPipeline(d.dev,pipeline,nullptr);
        vkDestroyPipelineLayout(d.dev,layout,nullptr);
        vkDestroyDescriptorPool(d.dev,pool,nullptr);
        vkDestroyDescriptorSetLayout(d.dev,setLayout,nullptr);
        vkDestroyShaderModule(d.dev,shader,nullptr);
    }
};
}
