// This translation unit deliberately has no private renderer includes.
#include "RenderPass.h"
#include <cstring>
#include <memory>
#include <new>

namespace {
constexpr uint32_t kernel[]={
#include "filterImage.inc"
};
constexpr VkDescriptorType types[]{
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
};
struct Effect {uint32_t strength,ordinal,reset;};
struct Allocation {
    VkDevice device{};
    VkBuffer state{};
    VkDeviceMemory memory{};
    ~Allocation(){
        vkDestroyBuffer(device,state,nullptr);
        vkFreeMemory(device,memory,nullptr);
    }
};
struct Stream {
    std::shared_ptr<Allocation> data;
    VkDeviceSize offset{};
};
struct Filter {
    VkDevice device{};
    Stream streams[2];
    VkDescriptorSetLayout descriptors{};
    VkPipelineLayout layout{};
    VkShaderModule shader{};
    VkPipeline pipeline{};
    VkDescriptorPool pool{};
    VkDescriptorSet sets[6]{};
    uint32_t slots{},count{},family{},strength{},failSequence{},failEye{},pendingSlot{};
    uint64_t ordinal[2]{},pending[2]{};
    bool history{},attempt{},failed{},cancelled{};
    ~Filter(){
        if(attempt)std::terminate();
        vkDestroyDescriptorPool(device,pool,nullptr);
        vkDestroyPipeline(device,pipeline,nullptr);
        vkDestroyShaderModule(device,shader,nullptr);
        vkDestroyPipelineLayout(device,layout,nullptr);
        vkDestroyDescriptorSetLayout(device,descriptors,nullptr);
    }

    VkResult init(const StudioRenderCreate& c,bool temporal,uint32_t revision){
        device=c.device;family=c.queueFamily;slots=c.slots;count=c.viewCount;history=temporal;
        strength=c.config[0]+revision;
        failSequence=c.config[1];failEye=c.config[2];
        // One 256-aligned word per view, shared across slots for a temporal
        // pass. For the independent pass the word is just slot scratch.
        auto data=std::make_shared<Allocation>();
        data->device=device;
        auto& state=data->state;
        auto& memory=data->memory;
        streams[0]={data,0};
        if(count==2)streams[1]={data,256};
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        b.size=(history?2u:slots)*256u;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
#define TRY(call) do {auto rc=(call);if(rc!=VK_SUCCESS)return rc;} while(false)
        TRY(vkCreateBuffer(device,&b,nullptr,&state));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device,state,&req);
        VkPhysicalDeviceMemoryProperties heaps{};
        vkGetPhysicalDeviceMemoryProperties(c.physicalDevice,&heaps);
        VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        a.allocationSize=req.size;
        for(;a.memoryTypeIndex<heaps.memoryTypeCount;++a.memoryTypeIndex){
            if((req.memoryTypeBits&(1u<<a.memoryTypeIndex))&&
               (heaps.memoryTypes[a.memoryTypeIndex].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))break;
        }
        if(a.memoryTypeIndex==heaps.memoryTypeCount||req.size>b.size)return VK_ERROR_FEATURE_NOT_PRESENT;
        TRY(vkAllocateMemory(device,&a,nullptr,&memory));
        TRY(vkBindBufferMemory(device,state,memory,0));
        VkDescriptorSetLayoutBinding binding[5]{};
        for(uint32_t i=0;i<5;++i)binding[i]={i,types[i],1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        VkDescriptorSetLayoutCreateInfo d{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        d.bindingCount=5;d.pBindings=binding;
        TRY(vkCreateDescriptorSetLayout(device,&d,nullptr,&descriptors));
        VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Effect)};
        VkPipelineLayoutCreateInfo l{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        l.setLayoutCount=1;l.pSetLayouts=&descriptors;l.pushConstantRangeCount=1;l.pPushConstantRanges=&push;
        TRY(vkCreatePipelineLayout(device,&l,nullptr,&layout));
        VkShaderModuleCreateInfo s{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        s.pCode=kernel;s.codeSize=sizeof(kernel);
        TRY(vkCreateShaderModule(device,&s,nullptr,&shader));
        VkComputePipelineCreateInfo p{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        p.layout=layout;
        p.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        p.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;p.stage.module=shader;p.stage.pName="filterImage";
        TRY(vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&p,nullptr,&pipeline));
        auto size=slots*count;
        VkDescriptorPoolSize sizes[]={{types[0],size},{types[1],size*3},{types[2],size}};
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets=size;poolInfo.poolSizeCount=3;poolInfo.pPoolSizes=sizes;
        TRY(vkCreateDescriptorPool(device,&poolInfo,nullptr,&pool));
        VkDescriptorSetLayout layouts[6];
        for(auto& v:layouts)v=descriptors;
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool=pool;alloc.pSetLayouts=layouts;alloc.descriptorSetCount=size;
        return vkAllocateDescriptorSets(device,&alloc,sets);
#undef TRY
    }

    bool dispatch(const StudioRenderRecord& r,uint32_t i){
        const auto& v=r.views[i];
        const auto* p=v.ports;
        if(v.portCount!=4||!p[0].image||!p[0].view||!p[1].buffer||!p[2].image||!p[2].view||!p[3].buffer||
           p[0].layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL||p[2].layout!=VK_IMAGE_LAYOUT_GENERAL||
           !(p[0].imageUsage&VK_IMAGE_USAGE_SAMPLED_BIT)||!(p[2].imageUsage&VK_IMAGE_USAGE_STORAGE_BIT)||
           !(p[1].bufferUsage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||!(p[3].bufferUsage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
           (history&&cancelled&&!v.reset)||v.sample!=(v.reset?1:ordinal[i]+1))return false;
        for(uint32_t j=0;j<4;++j)if(p[j].queueFamily!=family||p[j].stages!=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT||
                                     !p[j].accessMask)return false;
        auto set=sets[r.slot*count+i];
        VkDescriptorImageInfo images[2]{{{},p[0].view,p[0].layout},{{},p[2].view,p[2].layout}};
        VkDescriptorBufferInfo buffers[3]{{p[1].buffer,p[1].offset,p[1].bytes},
            {p[3].buffer,p[3].offset,p[3].bytes},{streams[i].data->state,history?streams[i].offset:r.slot*256ull,4}};
        VkWriteDescriptorSet writes[5]{};
        for(uint32_t j=0;j<5;++j){
            auto& w=writes[j];w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet=set;w.dstBinding=j;w.descriptorCount=1;w.descriptorType=types[j];
        }
        writes[0].pImageInfo=images;writes[2].pImageInfo=images+1;
        writes[1].pBufferInfo=buffers;writes[3].pBufferInfo=buffers+1;writes[4].pBufferInfo=buffers+2;
        vkUpdateDescriptorSets(device,5,writes,0,nullptr);
        Effect params{strength,uint32_t(v.sample),v.reset||!history};
        vkCmdBindDescriptorSets(r.commands,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
        vkCmdPushConstants(r.commands,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),&params);
        vkCmdDispatch(r.commands,(p[0].extent.width+7)/8,(p[0].extent.height+7)/8,1);
        ++r.commandsRecorded->dispatches;
        pending[i]=v.sample;
        if(!failed&&failSequence&&r.sequence==failSequence&&(!failEye||
           (v.id&&v.id[0]==char('A'+failEye-1)))){
            failed=true;
            return false;
        }
        return true;
    }
};
}

int32_t prepare(const StudioRenderCreate* c,void** out,bool history,uint32_t revision){
    if(!c||c->size<sizeof(*c)||c->abi!=STUDIO_RENDER_PASS_ABI||!c->slots||c->slots>3||
       !c->viewCount||c->viewCount>(history?2u:1u)||c->configWords!=3||c->config[0]>63||
       !c->getInstanceProcAddr||!c->getDeviceProcAddr||!out)return STUDIO_PASS_INCOMPATIBLE;
    constexpr const char* names[]{"source","guide","target","counters"};
    constexpr uint32_t access[]{STUDIO_PASS_SAMPLE,STUDIO_PASS_READ,STUDIO_PASS_WRITE,STUDIO_PASS_WRITE};
    for(uint32_t i=0;i<c->viewCount;++i){
        auto& v=c->views[i];
        if(v.size<sizeof(v)||v.portCount!=4||bool(v.id)!=history)return STUDIO_PASS_INCOMPATIBLE;
        auto p=v.ports;
        for(uint32_t j=0;j<4;++j){
            if(p[j].size<sizeof(*p)||p[j].access!=access[j]||std::strcmp(p[j].name,names[j])||
               p[j].image||p[j].view||p[j].buffer)return STUDIO_PASS_INCOMPATIBLE;
            if(j%2==0&&(p[j].format!=VK_FORMAT_R8G8B8A8_UNORM||p[j].samples!=VK_SAMPLE_COUNT_1_BIT||
                p[j].viewType!=VK_IMAGE_VIEW_TYPE_2D||p[j].rect.extent.width!=p[0].extent.width||
                p[j].rect.extent.height!=p[0].extent.height||p[j].rect.extent.width!=p[j].extent.width||
                p[j].rect.extent.height!=p[j].extent.height))return STUDIO_PASS_INCOMPATIBLE;
        }
        if(p[1].bytes!=4||p[3].bytes!=16)return STUDIO_PASS_INCOMPATIBLE;
    }
    std::unique_ptr<Filter> context(new(std::nothrow) Filter);
    if(!context)return STUDIO_PASS_FAILED;
    VkResult result;
    try{result=context->init(*c,history,revision);}
    catch(...){return STUDIO_PASS_FAILED;}
    if(result==VK_ERROR_DEVICE_LOST)return STUDIO_PASS_DEVICE_LOST;
    if(result!=VK_SUCCESS)return STUDIO_PASS_FAILED;
    *out=context.release();return STUDIO_PASS_OK;
}
int32_t record(void* ptr,const StudioRenderRecord* r){
    auto& f=*static_cast<Filter*>(ptr);
    if(f.attempt||!r||r->size<sizeof(*r)||r->slot>=f.slots||r->viewCount!=f.count||
       !r->commands||!r->epoch||!r->origin||!r->sequence)return STUDIO_PASS_INCOMPATIBLE;
    f.attempt=true;f.pendingSlot=r->slot;
    vkCmdBindPipeline(r->commands,VK_PIPELINE_BIND_POINT_COMPUTE,f.pipeline);
    for(uint32_t i=0;i<f.count;++i)if(!f.dispatch(*r,i))return STUDIO_PASS_FAILED;
    return STUDIO_PASS_OK;
}
void commit(void* ptr,const StudioRenderCommit* c){
    auto& f=*static_cast<Filter*>(ptr);
    if(!f.attempt||!c||c->slot!=f.pendingSlot||bool(c->completion)!=bool(c->submitted)||
       bool(c->value)!=bool(c->submitted))std::terminate();
    f.attempt=false;
    f.cancelled=!c->submitted;
    if(c->submitted)for(uint32_t i=0;i<f.count;++i)f.ordinal[i]=f.pending[i];
}
int32_t inherit(void* dst,uint32_t i,const void* src,uint32_t j){
    auto& f=*static_cast<Filter*>(dst);
    auto& old=*static_cast<const Filter*>(src);
    if(!old.history||!f.history||i>=f.count||j>=old.count||old.attempt)return STUDIO_PASS_FAILED;
    f.streams[i]=old.streams[j];
    f.ordinal[i]=old.ordinal[j];
    return STUDIO_PASS_OK;
}
void destroy(void* ptr){delete static_cast<Filter*>(ptr);}
