#include "Pipeline.hpp"
#include "../Device.hpp"
#include <algorithm>
#include <bit>
#include <cstring>

namespace studio::gpu {
namespace {
void require(bool ok,const char* why){if(!ok)throw std::invalid_argument(why);}
VkDeviceAddress baseAddress(VkDevice device,VkBuffer buffer){
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer=buffer;
    auto base=vkGetBufferDeviceAddress(device,&info);
    require(base!=0,"Missing ray buffer address");
    return base;
}
VkDeviceSize aligned(VkDeviceSize value,VkDeviceSize alignment){
    require(std::has_single_bit(alignment)&&value<=UINT64_MAX-alignment+1,"Invalid shader group alignment");
    return (value+alignment-1)&~(alignment-1);
}
}
struct TracePipeline::Storage {
    Device& device;
    Buffer table;
    uint32_t stack{};
    bool dynamic{};
    VkPipeline pipeline{};
    VkStridedDeviceAddressRegionKHR generation{},miss{},hit{},callable{};
    explicit Storage(Device& d):device(d){}
    ~Storage(){if(pipeline)vkDestroyPipeline(device.dev,pipeline,nullptr);}
};
TracePipeline::TracePipeline(Device& d,VkPipelineLayout layout,
        std::span<const VkPipelineShaderStageCreateInfo> stages,uint32_t recursion,bool dynamicStack):
        data(std::make_shared<Storage>(d)){
    require(d.raySupport&&d.raySupport->trace,"Ray tracing pipelines unavailable");
    const auto& api=*d.raySupport;
    const auto& limits=api.traceLimits;
    require(layout&&recursion&&recursion<=limits.maxRayRecursionDepth,"Invalid trace layout or recursion depth");
    require(stages.size()>=3&&stages.size()<=65536&&stages.front().stage==VK_SHADER_STAGE_RAYGEN_BIT_KHR,
            "Expected ray generation, miss and triangle hit stages");
    std::vector<VkRayTracingShaderGroupCreateInfoKHR> groups;
    groups.reserve(stages.size());
    auto group=[&](VkRayTracingShaderGroupTypeKHR type){
        auto& g=groups.emplace_back();
        g.sType=VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
        g.type=type;
        g.generalShader=g.closestHitShader=g.anyHitShader=g.intersectionShader=VK_SHADER_UNUSED_KHR;
    };
    for(const auto& stage:stages)
        require(stage.module&&stage.pName&&stage.pName[0],"Missing ray shader or entry");
    uint32_t i{},misses{},hits{},callables{};
    auto next=[&](VkShaderStageFlagBits kind){return i<stages.size()&&stages[i].stage==kind;};
    auto general=[&]{
        group(VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR);
        groups.back().generalShader=i++;
    };
    general();
    while(next(VK_SHADER_STAGE_MISS_BIT_KHR)){++misses;general();}
    while(next(VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR)){
        ++hits;
        group(VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR);
        auto& g=groups.back();
        g.closestHitShader=i++;
        if(next(VK_SHADER_STAGE_ANY_HIT_BIT_KHR))g.anyHitShader=i++;
        if(next(VK_SHADER_STAGE_INTERSECTION_BIT_KHR)){
            g.type=VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR;
            g.intersectionShader=i++;
        }
    }
    while(next(VK_SHADER_STAGE_CALLABLE_BIT_KHR)){++callables;general();}
    require(misses&&hits&&i==stages.size(),"Missing group or invalid SBT group order");
    VkDynamicState state=VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR;
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount=1;dynamic.pDynamicStates=&state;
    VkRayTracingPipelineCreateInfoKHR create{VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR};
    create.stageCount=uint32_t(stages.size());
    create.groupCount=uint32_t(groups.size());
    if(dynamicStack)create.pDynamicState=&dynamic;
    create.pStages=stages.data();create.pGroups=groups.data();
    create.layout=layout;create.maxPipelineRayRecursionDepth=recursion;
    STUDIO_VK(api.pipelines(d.dev,{},{},1,&create,nullptr,&data->pipeline));

    // Vulkan's conservative group-stack formula, including the callable
    // invocation reserve. The query operates on groups, not stage indices.
    uint64_t generation{},miss{},closest{},any{},intersect{},callable{};
    auto sizeOf=[&](uint32_t group,VkShaderGroupShaderKHR slot,uint64_t& maximum){
        auto bytes=api.stackSize(d.dev,data->pipeline,group,slot);
        require(bytes<=UINT32_MAX,"Invalid shader group stack size");
        maximum=std::max<uint64_t>(maximum,bytes);
    };
    for(uint32_t n=0;n<groups.size();++n){
        auto& g=groups[n];
        if(g.generalShader!=VK_SHADER_UNUSED_KHR)
            sizeOf(n,VK_SHADER_GROUP_SHADER_GENERAL_KHR,!n?generation:n<=misses?miss:callable);
        if(g.closestHitShader!=VK_SHADER_UNUSED_KHR)sizeOf(n,VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR,closest);
        if(g.anyHitShader!=VK_SHADER_UNUSED_KHR)sizeOf(n,VK_SHADER_GROUP_SHADER_ANY_HIT_KHR,any);
        if(g.intersectionShader!=VK_SHADER_UNUSED_KHR)sizeOf(n,VK_SHADER_GROUP_SHADER_INTERSECTION_KHR,intersect);
    }
    const auto fixed=generation+std::max({closest,miss,intersect+any})+2*callable;
    const auto tail=std::max(closest,miss);
    require(fixed<=UINT32_MAX&&(!tail||recursion-1<=(UINT32_MAX-fixed)/tail),"Trace stack size overflow");
    data->stack=uint32_t(fixed+(recursion-1)*tail);
    data->dynamic=dynamicStack;

    // The driver returns packed handles. Region start alignment and record
    // stride alignment can differ, as can the VMA allocation's device base.
    const auto record=limits.shaderGroupHandleSize;
    const auto stride=aligned(record,limits.shaderGroupHandleAlignment);
    const auto alignment=limits.shaderGroupBaseAlignment;
    require(record&&stride<=limits.maxShaderGroupStride&&std::has_single_bit(alignment),"Unsupported SBT limits");
    std::vector<std::byte> handles(groups.size()*record);
    STUDIO_VK(api.handles(d.dev,data->pipeline,0,create.groupCount,handles.size(),handles.data()));
    const auto size=alignment-1+aligned(stride,alignment)+aligned(stride*misses,alignment)+
                    (callables?aligned(stride*hits,alignment)+stride*callables:stride*hits);
    data->table=d.buffer(size,bufferUsage(Use::ShaderTable),true,false,BufferSharing::GraphicsCompute);
    const auto base=baseAddress(d.dev,data->table.handle);
    std::vector<std::byte> packed(size);
    auto cursor=base;
    uint32_t index{};
    auto region=[&](uint32_t count){
        const auto start=aligned(cursor,alignment);
        for(uint32_t j=0;j<count;++j)
            std::memcpy(packed.data()+(start-base)+j*stride,handles.data()+size_t(index++)*record,record);
        cursor=start+stride*count;
        return VkStridedDeviceAddressRegionKHR{start,stride,stride*count};
    };
    data->generation=region(1);
    data->miss=region(misses);
    data->hit=region(hits);
    if(callables)data->callable=region(callables);
    data->table.write(packed.data(),packed.size());
}
VkPipeline TracePipeline::handle()const noexcept{return data->pipeline;}
VkDeviceSize TracePipeline::tableBytes()const noexcept{return data->table.bytes;}
uint32_t TracePipeline::stackBytes()const noexcept{return data->stack;}
Binding TracePipeline::table(Graph& graph,Resources& pool)const{
    pool.activeSlot(graph);
    const auto queue=graph.queue();
    require(queue.device==data->device.dev&&queue.rayTracingPipeline,"Trace table on incompatible device");
    const auto& table=data->table;
    Producer upload{queue,{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},1,0,table.identity};
    return {pool.external({table.handle,0,table.bytes,table.usage,{},table.identity,table.concurrent},
                          upload,data,"Shader table"),
            Use::ShaderTable};
}
void TracePipeline::validate(Extent size)const{
    validate(data->device,size);
}
void TracePipeline::validate(const Device& device,Extent size){
    require(device.raySupport&&device.raySupport->trace,"Ray tracing pipelines unavailable");
    const auto& limits=device.props.limits;
    uint64_t available=device.raySupport->traceLimits.maxRayDispatchInvocationCount;
    for(size_t i=0;i<3;i++){
        const auto axis=uint64_t(limits.maxComputeWorkGroupCount[i])*limits.maxComputeWorkGroupSize[i];
        require(size[i]&&size[i]<=axis&&size[i]<=available,"Trace dimensions exceed device limits");
        available/=size[i];
    }
}
VkDeviceAddress TracePipeline::address(const Graph& graph,Binding checked)const{
    const auto& device=data->device;
    require(device.raySupport->indirect&&graph.queue().device==device.dev&&checked.use==Use::TraceIndirect,
            "Indirect ray tracing unavailable or invalid input");
    const auto range=graph.resolve(checked);
    require(range.bytes==sizeof(VkTraceRaysIndirectCommandKHR)&&range.offset%4==0,"Invalid indirect trace range");
    return baseAddress(device.dev,range.handle)+range.offset;
}
void TracePipeline::trace(VkCommandBuffer cmd,Extent size,VkDeviceAddress indirect)const{
    validate(size);
    const auto& t=*data;
    const auto& api=*t.device.raySupport;
    if(t.dynamic)api.setStack(cmd,t.stack);
    if(indirect){
        require(api.indirect&&indirect%4==0,"Unsupported indirect trace address");
        api.indirect(cmd,&t.generation,&t.miss,&t.hit,&t.callable,indirect);
    }else api.trace(cmd,&t.generation,&t.miss,&t.hit,&t.callable,size[0],size[1],size[2]);
}
}
