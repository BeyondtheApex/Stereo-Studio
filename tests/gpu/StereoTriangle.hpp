#pragma once
#include "TestShader.hpp"
#include <utility>

namespace studio::gpu::test {
struct StereoLayout {
    VkDescriptorSetLayout descriptors{};
    const VkPipelineVertexInputStateCreateInfo* vertexInputs{};
    bool alpha{};
};
struct StereoTriangle {
    Device& vk;
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    std::array<VkShaderModule,2> shaders{};
    explicit StereoTriangle(Device& d):vk(d){}
    ~StereoTriangle() {
        if(pipeline) vkDestroyPipeline(vk.dev,pipeline,nullptr);
        if(layout) vkDestroyPipelineLayout(vk.dev,layout,nullptr);
        for(auto s:shaders) if(s) vkDestroyShaderModule(vk.dev,s,nullptr);
    }
    void create(VkFormat format,const std::filesystem::path& vertexFile="vert.spv",
                const std::filesystem::path& fragmentFile="frag.spv",StereoLayout options={}) {
        VkPipelineLayoutCreateInfo lc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        if(options.descriptors){lc.setLayoutCount=1;lc.pSetLayouts=&options.descriptors;}
        STUDIO_VK(vkCreatePipelineLayout(vk.dev,&lc,nullptr,&layout));
        shaders[0]=fixtureShader(vk,vertexFile);
        shaders[1]=fixtureShader(vk,fragmentFile);
        VkPipelineShaderStageCreateInfo stages[2]{};
        for(unsigned i=0;i<2;++i) {
            stages[i].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[i].stage=i?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_VERTEX_BIT;
            stages[i].module=shaders[i];
            stages[i].pName="main";
        }
        VkPipelineRenderingCreateInfo render{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        render.viewMask=3;
        render.colorAttachmentCount=1;
        render.pColorAttachmentFormats=&format;
        VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        input.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount=1;
        viewport.scissorCount=1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState color{};
        color.colorWriteMask=15;
        if(options.alpha){
            color.blendEnable=VK_TRUE;
            color.srcColorBlendFactor=VK_BLEND_FACTOR_SRC_ALPHA;
            color.dstColorBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            color.srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
            color.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        }
        VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blending.attachmentCount=1;
        blending.pAttachments=&color;
        const VkDynamicState dynamicStates[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount=2;
        dynamic.pDynamicStates=dynamicStates;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,&render};
        ci.stageCount=2;ci.pStages=stages;ci.pVertexInputState=options.vertexInputs?options.vertexInputs:&vertex;ci.pInputAssemblyState=&input;
        ci.pViewportState=&viewport;ci.pRasterizationState=&raster;ci.pMultisampleState=&samples;
        ci.pColorBlendState=&blending;ci.pDynamicState=&dynamic;ci.layout=layout;
        STUDIO_VK(vkCreateGraphicsPipelines(vk.dev,VK_NULL_HANDLE,1,&ci,nullptr,&pipeline));
    }
    template<class Draw>
    void record(VkCommandBuffer cmd,Image& out,Draw&& drawCommand)const {
        record(cmd,out.view,out.extent,std::forward<Draw>(drawCommand));
    }
    template<class Draw>
    void record(VkCommandBuffer cmd,VkImageView view,VkExtent2D extent,Draw&& drawCommand)const {
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView=view;
        color.imageLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo pass{VK_STRUCTURE_TYPE_RENDERING_INFO};
        pass.renderArea.extent=extent;
        pass.layerCount=1;
        pass.viewMask=3;
        pass.colorAttachmentCount=1;
        pass.pColorAttachments=&color;
        vkCmdBeginRendering(cmd,&pass);
        VkRect2D scissor{{0,0},extent};
        VkViewport vp{0,0,float(extent.width),float(extent.height),0,1};
        vkCmdSetViewport(cmd,0,1,&vp);
        vkCmdSetScissor(cmd,0,1,&scissor);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        drawCommand(cmd);
        vkCmdEndRendering(cmd);
    }
    void draw(Image& out) {
        vk.immediate([&](VkCommandBuffer cmd) {
            out.to(cmd,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            record(cmd,out,[](VkCommandBuffer c){vkCmdDraw(c,3,1,0,0);});
        });
    }
};
} // namespace studio::gpu::test
