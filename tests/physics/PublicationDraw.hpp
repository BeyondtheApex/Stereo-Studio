#pragma once
#include "Download.hpp"
#include <array>

namespace studio_test {
// Draw four independent triangles into four float pixels. The first two carry
// the world positions and quaternion w values observed by the vertex shader.
// The other two carry the center of the membrane and one fluid particle.
struct PublicationDraw {
    explicit PublicationDraw(const PhysicsDevice& d):download(d),device(d.device) {}
    Download download;
    VkDevice device{};
    VkImage color{};
    VkImageView view{};
    VkDeviceMemory allocation{};
    VkRenderPass pass{};
    VkFramebuffer framebuffer{};
    VkDescriptorSetLayout layout{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkPipelineLayout interfaceLayout{};
    VkPipeline pipeline{};
    VkShaderModule vs{},fs{};
    VkQueryPool times{};
    static constexpr uint32_t pixels=4;
    static constexpr VkFormat format=VK_FORMAT_R32G32B32A32_SFLOAT;
    static constexpr VkImageSubresourceRange subresource{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    static constexpr VkRect2D rect{{0,0},{pixels,1}};
    struct Params {uint32_t count,padIndex,flags,bodyCount;};

    void target() {
        VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        im.imageType=VK_IMAGE_TYPE_2D; im.format=format; im.extent={pixels,1,1};
        im.mipLevels=im.arrayLayers=1; im.samples=VK_SAMPLE_COUNT_1_BIT;
        im.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        vk(vkCreateImage(device,&im,nullptr,&color),"publication image");
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device,color,&req);
        VkPhysicalDeviceMemoryProperties mem{};
        vkGetPhysicalDeviceMemoryProperties(download.d.physicalDevice,&mem);
        uint32_t type=0;
        for (;type<mem.memoryTypeCount;type++)
            if ((req.memoryTypeBits&(1u<<type)) && (mem.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) break;
        check(type<mem.memoryTypeCount,"publication image memory");
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize=req.size; alloc.memoryTypeIndex=type;
        vk(vkAllocateMemory(device,&alloc,nullptr,&allocation),"publication allocation");
        vk(vkBindImageMemory(device,color,allocation,0),"publication binding");
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=color; vi.viewType=VK_IMAGE_VIEW_TYPE_2D; vi.format=format; vi.subresourceRange=subresource;
        vk(vkCreateImageView(device,&vi,nullptr,&view),"publication view");
        VkAttachmentDescription output{};
        output.format=format; output.samples=VK_SAMPLE_COUNT_1_BIT;
        output.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR; output.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        output.finalLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=1; sub.pColorAttachments=&ref;
        VkSubpassDependency toCopy{0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,0};
        VkRenderPassCreateInfo pc{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        pc.attachmentCount=1; pc.pAttachments=&output;
        pc.subpassCount=1; pc.pSubpasses=&sub;
        pc.dependencyCount=1; pc.pDependencies=&toCopy;
        vk(vkCreateRenderPass(device,&pc,nullptr,&pass),"publication render pass");
        VkFramebufferCreateInfo fc{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fc.renderPass=pass; fc.attachmentCount=1; fc.pAttachments=&view;
        fc.width=pixels; fc.height=fc.layers=1;
        vk(vkCreateFramebuffer(device,&fc,nullptr,&framebuffer),"publication framebuffer");
    }

    void shaders() {
        VkDescriptorSetLayoutBinding bindings[3]{};
        for (uint32_t i=0;i<3;i++) bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr};
        VkDescriptorSetLayoutCreateInfo lc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        lc.bindingCount=3; lc.pBindings=bindings;
        vk(vkCreateDescriptorSetLayout(device,&lc,nullptr,&layout),"publication bindings");
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,3};
        VkDescriptorPoolCreateInfo dc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dc.maxSets=1; dc.poolSizeCount=1; dc.pPoolSizes=&size;
        vk(vkCreateDescriptorPool(device,&dc,nullptr,&pool),"publication descriptor pool");
        VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        sa.descriptorPool=pool; sa.descriptorSetCount=1; sa.pSetLayouts=&layout;
        vk(vkAllocateDescriptorSets(device,&sa,&set),"publication descriptor set");
        VkPushConstantRange params{VK_SHADER_STAGE_VERTEX_BIT,0,sizeof(Params)};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount=1; pl.pSetLayouts=&layout; pl.pushConstantRangeCount=1; pl.pPushConstantRanges=&params;
        vk(vkCreatePipelineLayout(device,&pl,nullptr,&interfaceLayout),"publication layout");
        static constexpr uint32_t vert[]={
#include "probeVertex.inc"
        };
        static constexpr uint32_t frag[]={
#include "probeFragment.inc"
        };
        auto make=[&](auto& code,VkShaderStageFlagBits stage,VkShaderModule& module) {
            VkShaderModuleCreateInfo sc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            sc.codeSize=sizeof(code); sc.pCode=code;
            vk(vkCreateShaderModule(device,&sc,nullptr,&module),"publication shader");
            VkPipelineShaderStageCreateInfo si{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            si.stage=stage; si.module=module; si.pName="main";
            return si;
        };
        const VkPipelineShaderStageCreateInfo stages[]={make(vert,VK_SHADER_STAGE_VERTEX_BIT,vs),make(frag,VK_SHADER_STAGE_FRAGMENT_BIT,fs)};
        VkPipelineVertexInputStateCreateInfo iv{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport{0,0,float(pixels),1,0,1};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount=1; vp.pViewports=&viewport; vp.scissorCount=1; vp.pScissors=&rect;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode=VK_POLYGON_MODE_FILL; rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.colorWriteMask=0xf;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount=1; blend.pAttachments=&attachment;
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount=2; info.pStages=stages; info.layout=interfaceLayout; info.renderPass=pass;
        info.pVertexInputState=&iv; info.pInputAssemblyState=&ia; info.pViewportState=&vp;
        info.pRasterizationState=&rs; info.pMultisampleState=&ms; info.pColorBlendState=&blend;
        vk(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&info,nullptr,&pipeline),"publication pipeline");
    }
    void init() {
        download.init();
        target();
        shaders();
        VkQueryPoolCreateInfo qc{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qc.queryType=VK_QUERY_TYPE_TIMESTAMP; qc.queryCount=2;
        vk(vkCreateQueryPool(device,&qc,nullptr,&times),"draw timestamps");
    }
    std::array<double,2> verify(const PhysicsState& s,const PhysicsPublishMetrics& t) {
        const auto& d=s.dynamics;
        const VkDescriptorBufferInfo pose=s.gpu.buffer ?
            VkDescriptorBufferInfo{s.gpu.buffer,0,s.gpu.bytes} : (d.pad.buffer ? d.pad : d.fluid);
        check(bool(pose.buffer),"draw has no published buffers");
        const VkDescriptorBufferInfo buffers[]={pose,d.pad.buffer ? d.pad : pose,d.fluid.buffer ? d.fluid : pose};
        VkWriteDescriptorSet writes[3]{};
        for (uint32_t i=0;i<3;i++) {
            auto& w=writes[i];
            w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet=set; w.dstBinding=i;
            w.descriptorCount=1; w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo=&buffers[i];
        }
        vkUpdateDescriptorSets(device,3,writes,0,nullptr);
        auto cmd=download.cmd;
        download.begin();
        if (t.readyValid) {
            vkCmdResetQueryPool(cmd,times,0,2);
            vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,times,0);
        }
        studio::bridge::recordPoseBarrier(cmd,s.gpu);
        studio::bridge::recordDynamicsBarrier(cmd,d);
        VkClearValue clear{};
        VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        bi.renderPass=pass; bi.framebuffer=framebuffer; bi.renderArea=rect;
        bi.clearValueCount=1; bi.pClearValues=&clear;
        vkCmdBeginRenderPass(cmd,&bi,VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,interfaceLayout,0,1,&set,0,nullptr);
        const bool sceneRows=!s.contacts.sampled;
        const auto count=sceneRows ? s.gpu.bodyCount : 0u;
        Params params{pixels,d.padRows*d.padColumns/2,(d.pad.buffer ? 1u:0u)|(d.fluid.buffer ? 2u:0u)|
                      (s.gpu.buffer ? 4u:0u),count};
        vkCmdPushConstants(cmd,interfaceLayout,VK_SHADER_STAGE_VERTEX_BIT,0,sizeof(params),&params);
        vkCmdDraw(cmd,pixels*3,1,0,0);
        vkCmdEndRenderPass(cmd);
        if (t.readyValid) vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,times,1);
        VkBufferImageCopy region{};
        region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        region.imageExtent={pixels,1,1};
        vkCmdCopyImageToBuffer(cmd,color,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,download.transfer,1,&region);
        // Independent transfer reads let the test compare rendered samples
        // with the original device values, without a second submission.
        for (uint32_t i=1;i<=2;i++) {
            if (!(params.flags&(1u<<(i-1)))) continue;
            VkBufferCopy c{buffers[i].offset+(i==1 ? params.padIndex*sizeof(P4):0),
                           (pixels+i-1)*sizeof(P4),sizeof(P4)};
            vkCmdCopyBuffer(cmd,buffers[i].buffer,download.transfer,1,&c);
        }
        if (sceneRows && s.gpu.buffer) {
            // Read Qw, X, Y, Z of the two drawn records. The offset is
            // checked again against the actual solver by the body tests.
            for (uint32_t i=0;i<2;i++) {
                auto base=count ? 112+28*i*(count-1) : 28*i;
                VkBufferCopy c{base+12,(pixels+2+i)*sizeof(P4),sizeof(P4)};
                vkCmdCopyBuffer(cmd,s.gpu.buffer,download.transfer,1,&c);
            }
        }
        download.finish();
        const auto* values=static_cast<const P4*>(download.mapped);
        auto matches=[&](uint32_t i,const P4& p) {
            const auto v=values[i];
            return std::abs(p.x-v.x)<1.e-5f && std::abs(p.y-v.y)<1.e-5f &&
                   std::abs(p.z-v.z)<1.e-5f && std::abs(p.w-v.w)<1.e-5f;
        };
        auto body=[](const RigidState& b) {return P4{b.position.x,b.position.y,b.position.z,b.rotation.w};};
        if (sceneRows) {
            for (uint32_t i=0;i<2;i++) {
                auto p=s.gpu.buffer ? values[pixels+2+i] : P4{};
                check(matches(i,{p.y,p.z,p.w,p.x}),"vertex shader saw stale scene poses");
            }
        } else check(matches(0,body(s.hand)) && matches(1,body(s.prop)),"vertex shader saw stale body poses");
        check(matches(2,d.pad.buffer ? values[4] : P4{}) &&
              matches(3,d.fluid.buffer ? values[5] : P4{}),"vertex shader saw stale dynamics");
        if (!t.readyValid) return {-1,-1};
        uint64_t stamp[2]{};
        vk(vkGetQueryPoolResults(device,times,0,2,sizeof(stamp),stamp,sizeof(uint64_t),
                                 VK_QUERY_RESULT_64_BIT),"draw timestamps");
        const auto mask=UINT64_MAX>>(64-t.timestampValidBits);
        const auto ms=t.timestampPeriodNs*1e-6;
        return {t.delayToMs(stamp[0]),double((stamp[1]-stamp[0])&mask)*ms};
    }
    ~PublicationDraw() {
        if (times) vkDestroyQueryPool(device,times,nullptr);
        if (pipeline) vkDestroyPipeline(device,pipeline,nullptr);
        if (fs) vkDestroyShaderModule(device,fs,nullptr);
        if (vs) vkDestroyShaderModule(device,vs,nullptr);
        if (interfaceLayout) vkDestroyPipelineLayout(device,interfaceLayout,nullptr);
        if (pool) vkDestroyDescriptorPool(device,pool,nullptr);
        if (layout) vkDestroyDescriptorSetLayout(device,layout,nullptr);
        if (framebuffer) vkDestroyFramebuffer(device,framebuffer,nullptr);
        if (pass) vkDestroyRenderPass(device,pass,nullptr);
        if (view) vkDestroyImageView(device,view,nullptr);
        if (color) vkDestroyImage(device,color,nullptr);
        if (allocation) vkFreeMemory(device,allocation,nullptr);
    }
};
} // namespace studio_test
