#include "Pipeline.hpp"
#include <algorithm>
#include <bit>

namespace studio::render {
using namespace wire;
namespace {
VkPipelineColorBlendAttachmentState blend(RenderBlend mode){
    VkPipelineColorBlendAttachmentState b{};
    b.colorWriteMask=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
    if(mode!=RenderBlend::Opaque){
        b.blendEnable=VK_TRUE;
        const bool add=mode==RenderBlend::Add;
        b.srcColorBlendFactor=add?VK_BLEND_FACTOR_ONE:VK_BLEND_FACTOR_SRC_ALPHA;
        b.dstColorBlendFactor=add?VK_BLEND_FACTOR_ONE:VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        b.colorBlendOp=b.alphaBlendOp=VK_BLEND_OP_ADD;
        b.srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
        b.dstAlphaBlendFactor=b.dstColorBlendFactor;
    }
    return b;
}
}
void Pipeline::build(const Plan::Data& plan,const Pass& pass){
    const auto& limits=device.props.limits;
    const auto& step=plan.ir.steps[pass.index].value;
    const auto* compute=std::get_if<RenderDispatch>(&step);
    const auto* draw=std::get_if<RenderDraw>(&step);
    const auto* rays=std::get_if<RenderTrace>(&step);
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    std::vector<VkDescriptorBindingFlags> flags;
    const auto& extended=device.indexingLimits;
    const bool late=pass.images.updateAfterBind;
    std::array<std::array<uint32_t,6>,std::size(RenderStageNames)> counts{};
    std::array<uint32_t,6> totals{};
    for(auto& a:pass.arguments){
        const uint32_t kind=a.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER?0:a.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER?1:
            a.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE?2:a.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE?3:
            a.type==VK_DESCRIPTOR_TYPE_SAMPLER?4:5;
        // The entire declared capacity counts, even for a partially
        // initialized array or a smaller variable-count allocation.
        if(a.element)continue;
        totals[kind]+=a.descriptorCount;
        for(uint32_t i=0;i<counts.size();++i)if(a.stages&stageOf(RenderStage(i)))counts[i][kind]+=a.descriptorCount;
        bindings.push_back({a.binding,a.type,a.descriptorCount,a.stages,nullptr});
        if(pass.images.runtimeArrays)flags.push_back(a.flags);
    }
    // A pass uses one set. A late binding puts every descriptor in that
    // set under the update-after-bind limits, including the ordinary ones.
    const auto* ray=device.raySupport?&device.raySupport->limits:nullptr;
    const auto set=late?std::array{
        extended.maxDescriptorSetUpdateAfterBindStorageBuffers,
        extended.maxDescriptorSetUpdateAfterBindUniformBuffers,
        extended.maxDescriptorSetUpdateAfterBindSampledImages,
        extended.maxDescriptorSetUpdateAfterBindStorageImages,
        extended.maxDescriptorSetUpdateAfterBindSamplers,
        ray?ray->maxDescriptorSetUpdateAfterBindAccelerationStructures:0u
    }:std::array{
        limits.maxDescriptorSetStorageBuffers,limits.maxDescriptorSetUniformBuffers,
        limits.maxDescriptorSetSampledImages,limits.maxDescriptorSetStorageImages,limits.maxDescriptorSetSamplers,
        ray?ray->maxDescriptorSetAccelerationStructures:0u
    };
    ensure(totals[0]<=set[0],"Storage buffer descriptor set limit");
    ensure(totals[1]<=set[1],"Uniform buffer descriptor set limit");
    ensure(totals[2]<=set[2],"Sampled image descriptor set limit");
    ensure(totals[3]<=set[3],"Storage image descriptor set limit");
    ensure(totals[4]<=set[4],"Sampler descriptor set limit");
    ensure(totals[5]<=set[5],"Acceleration structure descriptor limit");
    const auto perStage=late?std::array{
        extended.maxPerStageDescriptorUpdateAfterBindStorageBuffers,
        extended.maxPerStageDescriptorUpdateAfterBindUniformBuffers,
        extended.maxPerStageDescriptorUpdateAfterBindSampledImages,
        extended.maxPerStageDescriptorUpdateAfterBindStorageImages,
        extended.maxPerStageDescriptorUpdateAfterBindSamplers,
        ray?ray->maxPerStageDescriptorUpdateAfterBindAccelerationStructures:0u
    }:std::array{
        limits.maxPerStageDescriptorStorageBuffers,limits.maxPerStageDescriptorUniformBuffers,
        limits.maxPerStageDescriptorSampledImages,limits.maxPerStageDescriptorStorageImages,
        limits.maxPerStageDescriptorSamplers,ray?ray->maxPerStageDescriptorAccelerationStructures:0u
    };
    const auto resources=late?extended.maxPerStageUpdateAfterBindResources:limits.maxPerStageResources;
    for(uint32_t i=0;i<counts.size();++i){
        const auto& [storage,uniform,sampled,images,samplers,structures]=counts[i];
        // Standalone samplers and acceleration structures have separate limits.
        const bool fragment=draw&&RenderStage(i)==RenderStage::Fragment;
        const auto colors=fragment?draw->colors.size():0;
        ensure(storage<=perStage[0]&&uniform<=perStage[1]&&sampled<=perStage[2]&&images<=perStage[3]&&
            samplers<=perStage[4]&&structures<=perStage[5]&&
            colors+storage+uniform+sampled+images<=resources,"Per-stage descriptor limit");
        if(fragment){
            ensure(colors<=limits.maxFragmentOutputAttachments,"Fragment output attachment limit");
            ensure(colors+storage+images<=limits.maxFragmentCombinedOutputResources,"Fragment combined output resource limit");
        }
    }
    createLayout(bindings,{pass.constantStages,0,pass.constants?uint32_t(pass.constants->size()*4):0},flags);
    if(rays){
        std::vector<std::unique_ptr<gpu::ShaderStage>> modules;
        std::vector<VkPipelineShaderStageCreateInfo> stages;
        auto add=[&](const RenderShader& s){
            auto& module=modules.emplace_back(std::make_unique<gpu::ShaderStage>(
                vk,stageOf(s.stage),plan.programs.at(s.module).words,s.entry.c_str()));
            stages.push_back(module->info);
        };
        add(rays->generation);
        for(auto& s:rays->misses)add(s);
        for(const auto& hit:rays->hits){
            add(hit.closest);
            if(hit.any)add(*hit.any);
            if(hit.intersection)add(*hit.intersection);
        }
        for(const auto& s:rays->callables)add(s);
        trace=std::make_unique<gpu::TracePipeline>(device,layout,stages,rays->recursion,
            rays->budget&&rays->budget->stackBytes);
        bindPoint=VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR;
        return;
    }
    if(compute){
        createCompute(pass.first->words,compute->kernel.entry.c_str());
        return;
    }
    bindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
    auto& d=*draw;
    const auto& first=d.mesh?d.mesh->shader:d.vertex.value();
    gpu::ShaderStage front(vk,stageOf(first.stage),pass.first->words,first.entry.c_str());
    gpu::ShaderStage fragment(vk,stageOf(d.fragment.stage),pass.second->words,d.fragment.entry.c_str());
    std::optional<gpu::ShaderStage> task;
    VkPipelineShaderStageCreateInfo stages[3]{front.info,fragment.info};
    if(pass.task){
        const auto& shader=*d.mesh->task;
        task.emplace(vk,stageOf(shader.stage),pass.task->words,shader.entry.c_str());
        stages[2]=task->info;
    }
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkVertexInputBindingDescription binding{};
    if(d.stream){
        binding.stride=d.stream->stride;
        binding.inputRate=VK_VERTEX_INPUT_RATE_VERTEX;
        vi.vertexBindingDescriptionCount=1;
        vi.pVertexBindingDescriptions=&binding;
        vi.vertexAttributeDescriptionCount=uint32_t(pass.attributes.size());
        vi.pVertexAttributeDescriptions=pass.attributes.data();
    }
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology=d.topology==RenderTopology::Triangles?VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
         d.topology==RenderTopology::Lines?VK_PRIMITIVE_TOPOLOGY_LINE_LIST:VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount=vp.scissorCount=1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode=VK_POLYGON_MODE_FILL;rs.lineWidth=1;
    rs.cullMode=d.cull==RenderCull::None?VK_CULL_MODE_NONE:d.cull==RenderCull::Back?VK_CULL_MODE_BACK_BIT:VK_CULL_MODE_FRONT_BIT;
    rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;
    if(d.depth&&d.depth->bias){
        rs.depthBiasEnable=true;
        rs.depthBiasConstantFactor=d.depth->bias->constant;
        rs.depthBiasSlopeFactor=d.depth->bias->slope;
    }
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples=pass.samples;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable=d.depth.has_value();depth.depthWriteEnable=d.depth&&d.depth->write;
    if(d.depth)depth.depthCompareOp=compareOp(d.depth->compare);
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    std::array<VkPipelineColorBlendAttachmentState,8> states{};
    for(size_t i=0;i<d.colors.size();++i){
        auto& c=d.colors[i];
        ensure(device.independentBlend||c.blend==d.colors.front().blend,"Independent attachment blending unavailable");
        states[i]=blend(c.blend);
    }
    cb.attachmentCount=rendering.colorAttachmentCount=uint32_t(d.colors.size());
    cb.pAttachments=states.data();rendering.pColorAttachmentFormats=pass.colorFormats.data();
    rendering.viewMask=d.mask;
    rendering.depthAttachmentFormat=pass.depthFormat;
    const VkDynamicState dynamic[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount=2;ds.pDynamicStates=dynamic;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.pNext=&rendering;ci.layout=layout;ci.pStages=stages;ci.stageCount=task?3:2;
    if(!d.mesh){ci.pVertexInputState=&vi;ci.pInputAssemblyState=&ia;}
    ci.pViewportState=&vp;ci.pRasterizationState=&rs;
    ci.pMultisampleState=&ms;ci.pDepthStencilState=&depth;ci.pColorBlendState=&cb;ci.pDynamicState=&ds;
    STUDIO_VK(vkCreateGraphicsPipelines(device.dev,{},1,&ci,nullptr,&handle));
}
void Pipeline::start(VkCommandBuffer cmd,VkDescriptorSet set,const Pass& pass)const{
    auto data=pass.constants?std::as_bytes(std::span(*pass.constants)):std::span<const std::byte>{};
    start(cmd,set,pass.constantStages,data,trace?trace->handle():VK_NULL_HANDLE);
}
}
