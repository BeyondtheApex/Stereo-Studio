#pragma once
#include "Capabilities.hpp"

namespace geo {
constexpr uint32_t vertexCode[]{
#include "gridVertex.inc"
};
constexpr uint32_t meshCode[]{
#include "gridMesh.inc"
};
constexpr uint32_t fixedCode[]{
#include "gridFixed.inc"
};
constexpr uint32_t indexedCode[]{
#include "gridIndexed.inc"
};
constexpr uint32_t layerCode[]{
#include "gridLayer.inc"
};
struct Pipeline {
    Device& d;
    const Features& f;
    VkDescriptorSetLayout setLayout{};
    VkDescriptorPool pool{};
    std::array<VkDescriptorSet,count> sets{};
    VkPipelineLayout layout{};
    VkPipeline handle{};
    VkShaderModule geometry{},fragment{};
    explicit Pipeline(Device& device,const Features& features):d(device),f(features){}
    void descriptors(std::span<const VkImageView> textures){
        const uint32_t binding=f.fixed?0u:f.layer?2u:1u;
        const uint32_t slots=f.fixed?count:1;
        const uint32_t entries=f.indexing?count:1;
        constexpr auto type=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        VkDescriptorSetLayoutBinding texture{binding,type,entries,VK_SHADER_STAGE_FRAGMENT_BIT};
        VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.bindingCount=1;
        info.pBindings=&texture;
        STUDIO_VK(vkCreateDescriptorSetLayout(d.dev,&info,nullptr,&setLayout));
        VkDescriptorPoolSize capacity{type,slots*entries};
        VkDescriptorPoolCreateInfo create{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        create.maxSets=slots;
        create.poolSizeCount=1;
        create.pPoolSizes=&capacity;
        STUDIO_VK(vkCreateDescriptorPool(d.dev,&create,nullptr,&pool));
        std::array<VkDescriptorSetLayout,count> layouts;
        layouts.fill(setLayout);
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool=pool;
        allocate.descriptorSetCount=slots;
        allocate.pSetLayouts=layouts.data();
        STUDIO_VK(vkAllocateDescriptorSets(d.dev,&allocate,sets.data()));
        std::array<VkDescriptorImageInfo,count> views{};
        std::array<VkWriteDescriptorSet,count> writes{};
        ensure(textures.size()==slots*entries,"Unexpected number of sampled views");
        for(uint32_t i=0;i<slots*entries;++i)
            views[i]={{},textures[i],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        for(uint32_t slot=0;slot<slots;++slot){
            auto& write=writes[slot];
            write={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.descriptorCount=entries;
            write.descriptorType=type;
            write.dstSet=sets[slot];
            write.dstBinding=binding;
            write.pImageInfo=&views[slot*entries];
        }
        vkUpdateDescriptorSets(d.dev,slots,writes.data(),0,nullptr);
    }
    VkShaderModule shader(std::span<const uint32_t> code){
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize=code.size_bytes();
        info.pCode=code.data();
        VkShaderModule result{};
        STUDIO_VK(vkCreateShaderModule(d.dev,&info,nullptr,&result));
        return result;
    }
    VkShaderStageFlagBits stage()const{return f.mesh?VK_SHADER_STAGE_MESH_BIT_EXT:VK_SHADER_STAGE_VERTEX_BIT;}
    void prepare(std::span<const VkImageView> textures){
        descriptors(textures);
        VkPushConstantRange range{VkShaderStageFlags(stage()),0,sizeof(uint32_t)};
        VkPipelineLayoutCreateInfo description{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        description.setLayoutCount=1;
        description.pSetLayouts=&setLayout;
        description.pushConstantRangeCount=1;
        description.pPushConstantRanges=&range;
        STUDIO_VK(vkCreatePipelineLayout(d.dev,&description,nullptr,&layout));

        geometry=f.mesh?shader(meshCode):shader(vertexCode);
        fragment=f.layer?shader(layerCode):f.fixed?shader(fixedCode):shader(indexedCode);
        VkPipelineShaderStageCreateInfo stages[2]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,stage(),geometry,f.mesh?"gridMesh":"gridVertex"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,fragment,
                f.layer?"gridLayer":f.fixed?"gridFixed":"gridIndexed"}};
        VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport area{0,0,float(edge),float(edge),0,1};
        VkRect2D clip{{0,0},extent};
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount=viewport.scissorCount=1;
        viewport.pViewports=&area;
        viewport.pScissors=&clip;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState output{};
        output.colorWriteMask=15;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount=1;
        blend.pAttachments=&output;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount=1;
        rendering.pColorAttachmentFormats=&format;
        VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,&rendering};
        pipeline.stageCount=2;
        pipeline.pStages=stages;
        pipeline.layout=layout;
        if(!f.mesh){
            pipeline.pVertexInputState=&vertex;
            pipeline.pInputAssemblyState=&assembly;
        }
        pipeline.pViewportState=&viewport;
        pipeline.pRasterizationState=&raster;
        pipeline.pMultisampleState=&samples;
        pipeline.pColorBlendState=&blend;
        STUDIO_VK(vkCreateGraphicsPipelines(d.dev,{},1,&pipeline,nullptr,&handle));
    }
    void render(VkCommandBuffer cmd,VkImageView output,uint32_t width)const{
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView=output;
        color.imageLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea.extent=extent;
        rendering.layerCount=1;
        rendering.colorAttachmentCount=1;
        rendering.pColorAttachments=&color;
        vkCmdBeginRendering(cmd,&rendering);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,handle);
        vkCmdPushConstants(cmd,layout,stage(),0,sizeof(width),&width);
        auto bind=[&](uint32_t id){
            vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&sets[id],0,nullptr);
        };
        const auto cells=width*width;
        if(!f.fixed)bind(0);
        if(f.mesh)f.draw(cmd,cells/count,1,1);
        else if(f.fixed||f.table){
            for(uint32_t cell=0;cell<cells;++cell){
                if(f.fixed)bind(material(cell,width));
                vkCmdDraw(cmd,6,1,cell*6,0);
            }
        }else vkCmdDraw(cmd,cells*6,1,0,0);
        vkCmdEndRendering(cmd);
    }
    ~Pipeline(){
        vkDestroyPipeline(d.dev,handle,nullptr);
        vkDestroyShaderModule(d.dev,fragment,nullptr);
        vkDestroyShaderModule(d.dev,geometry,nullptr);
        vkDestroyPipelineLayout(d.dev,layout,nullptr);
        vkDestroyDescriptorPool(d.dev,pool,nullptr);
        vkDestroyDescriptorSetLayout(d.dev,setLayout,nullptr);
    }
};
}
