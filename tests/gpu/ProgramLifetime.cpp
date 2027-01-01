// Deterministic creation failures complement the driver-backed plan, graph
// and publication tests. This binary links Vulkan headers only.
#include "gpu/PipelineState.hpp"
#include "gpu/Dispatch.hpp"
#include <cstdio>
#include <string_view>

namespace {
using namespace studio::gpu;
enum class Failure { None, Support, Descriptors, Layout, Module, Pipeline };
Failure failure{};
struct Counts {
    unsigned checked{},descriptors{},layouts{},modules{},pipelines{},binds{},sets{},push{},direct{},indirect{};
} calls;
bool empty{};
template<class T>T id(uintptr_t x){return reinterpret_cast<T>(x);}
const auto device=id<VkDevice>(1);
const auto set=id<VkDescriptorSet>(2);
const auto command=id<VkCommandBuffer>(3);
const auto cache=id<VkPipelineCache>(4);
const auto buffer=id<VkBuffer>(5);
const auto descriptor=id<VkDescriptorSetLayout>(6);
const auto layout=id<VkPipelineLayout>(7);
const auto module=id<VkShaderModule>(8);
const auto pipeline=id<VkPipeline>(9);
constexpr uint32_t code[]={0x07230203u,1,2,3,4},words[]={9,1};
constexpr auto stage=VK_SHADER_STAGE_COMPUTE_BIT;
constexpr VkDescriptorSetLayoutBinding binding{7,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,stage,nullptr};
void check(bool ok){
    if(!ok)throw std::logic_error("Unexpected Vulkan arguments or resource lifetime");
}
}
VKAPI_ATTR void VKAPI_CALL vkGetDescriptorSetLayoutSupport(VkDevice d,const VkDescriptorSetLayoutCreateInfo* info,
                                                            VkDescriptorSetLayoutSupport* out){
    check(!empty&&d==device&&info->bindingCount==1&&info->pBindings[0].binding==7);
    ++calls.checked;
    out->supported=failure!=Failure::Support;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice d,const VkDescriptorSetLayoutCreateInfo* info,
                                                            const VkAllocationCallbacks*,VkDescriptorSetLayout* out){
    check(d==device&&calls.checked==1&&info->bindingCount==1&&!calls.descriptors);
    if(failure==Failure::Descriptors){
        // Failed creates need not return a usable output handle.
        *out=id<VkDescriptorSetLayout>(123);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    ++calls.descriptors;*out=descriptor;return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(VkDevice d,const VkPipelineLayoutCreateInfo* info,
                                                     const VkAllocationCallbacks*,VkPipelineLayout* out){
    check(d==device&&info->setLayoutCount==!empty&&info->pushConstantRangeCount==!empty);
    if(!empty)check(*info->pSetLayouts==descriptor&&info->pPushConstantRanges->stageFlags==stage&&
                    info->pPushConstantRanges->size==sizeof(words));
    if(failure==Failure::Layout){
        *out=id<VkPipelineLayout>(124);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    ++calls.layouts;*out=layout;return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(VkDevice d,const VkShaderModuleCreateInfo* info,
                                                    const VkAllocationCallbacks*,VkShaderModule* out){
    check(d==device&&calls.layouts==1&&info->pCode==code&&info->codeSize==sizeof(code));
    if(failure==Failure::Module)return VK_ERROR_OUT_OF_HOST_MEMORY;
    ++calls.modules;*out=module;return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice d,VkPipelineCache c,uint32_t count,
    const VkComputePipelineCreateInfo* info,const VkAllocationCallbacks*,VkPipeline* out){
    check(d==device&&c==cache&&count==1&&info->layout==layout&&calls.modules==1&&
        info->stage.module==module&&info->stage.stage==stage&&std::string_view(info->stage.pName)=="apply");
    if(failure==Failure::Pipeline)return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    ++calls.pipelines;*out=pipeline;return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice d,VkShaderModule m,const VkAllocationCallbacks*){
    check(d==device&&m==module&&calls.modules==1);--calls.modules;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice d,VkPipeline p,const VkAllocationCallbacks*){
    check(d==device&&p==pipeline&&calls.pipelines==1&&calls.layouts==1);--calls.pipelines;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(VkDevice d,VkPipelineLayout l,const VkAllocationCallbacks*){
    check(d==device&&l==layout&&calls.layouts==1&&!calls.pipelines&&!calls.modules);--calls.layouts;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(VkDevice d,VkDescriptorSetLayout s,const VkAllocationCallbacks*){
    check(d==device&&s==descriptor&&calls.descriptors==1&&!calls.layouts);--calls.descriptors;
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer cmd,VkPipelineBindPoint point,VkPipeline p){
    check(cmd==command&&point==VK_PIPELINE_BIND_POINT_COMPUTE&&p==pipeline&&!calls.modules);
    ++calls.binds;
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer cmd,VkPipelineBindPoint point,
    VkPipelineLayout l,uint32_t first,uint32_t n,const VkDescriptorSet* sets,uint32_t dynamic,const uint32_t*){
    check(cmd==command&&point==VK_PIPELINE_BIND_POINT_COMPUTE&&l==layout&&first==0&&n==1&&*sets==set&&!dynamic);
    ++calls.sets;
}
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cmd,VkPipelineLayout l,VkShaderStageFlags stages,
    uint32_t offset,uint32_t size,const void* values){
    check(cmd==command&&l==layout&&stages==stage&&!offset&&size==sizeof(words)&&values==words);
    ++calls.push;
}
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer cmd,uint32_t x,uint32_t y,uint32_t z){
    check(cmd==command&&x==2&&y==3&&z==4);++calls.direct;
}
VKAPI_ATTR void VKAPI_CALL vkCmdDispatchIndirect(VkCommandBuffer cmd,VkBuffer b,VkDeviceSize start){
    check(cmd==command&&b==buffer&&start==28);++calls.indirect;
}
int main()try{
    for(bool noBindings:{false,true})
    for(auto f:{Failure::Support,Failure::Descriptors,Failure::Layout,Failure::Module,Failure::Pipeline,Failure::None}){
        if(noBindings&&(f==Failure::Support||f==Failure::Descriptors))continue;
        calls={};failure=f;empty=noBindings;
        bool rejected=false;
        try{
            PipelineState state(device);
            if(empty)state.createLayout({},{});
            else state.createLayout(std::span(&binding,1),{stage,0,sizeof(words)});
            state.createCompute(code,"apply",cache);
            if(empty)state.start(command,{},0,{});
            else state.start(command,set,stage,std::as_bytes(std::span(words)));
            DispatchGroups{{2,3,4}}.record(command);
            DispatchGroups::indirect(command,buffer,28);
            check(calls.binds==1&&calls.push==!empty&&calls.sets==!empty&&calls.direct==1&&calls.indirect==1);
        }catch(const std::invalid_argument&){check(f==Failure::Support);rejected=true;}
        catch(const std::runtime_error&){check(f!=Failure::Support);rejected=true;}
        check(rejected==(f!=Failure::None)&&calls.checked==!empty);
        check(!calls.descriptors&&!calls.layouts&&!calls.modules&&!calls.pipelines);
    }
    std::puts("Verified unsupported layouts, four failed allocations, empty and bound compute programs");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
