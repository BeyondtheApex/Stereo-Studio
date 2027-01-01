#include "SharedBuffer.hpp"
#include "gpu/Device.hpp"
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#include <algorithm>
#include <bit>
#include <cstring>

namespace studio::gpu::interop {
namespace {
constexpr auto memoryKind=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr auto semaphoreKind=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr VkBufferUsageFlags usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|
                                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
std::atomic_uint64_t serial{};

template<class F> F proc(VkDevice device,const char* name){
    auto fn=vkGetDeviceProcAddr(device,name);
    ensure(fn!=nullptr,name);
    return reinterpret_cast<F>(fn);
}

bool interoperable(Device& d){
    if(!vkGetDeviceProcAddr(d.dev,"vkGetMemoryWin32HandleKHR")||
       !vkGetDeviceProcAddr(d.dev,"vkGetSemaphoreWin32HandleKHR")||
       !vkGetDeviceProcAddr(d.dev,"vkImportSemaphoreWin32HandleKHR"))return false;
    VkPhysicalDeviceExternalBufferInfo query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    query.usage=usage;query.handleType=memoryKind;
    VkExternalBufferProperties response{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(d.gpu,&query,&response);
    const auto memory=response.externalMemoryProperties;
    constexpr auto flags=VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    if((memory.externalMemoryFeatures&flags)!=flags||!(memory.compatibleHandleTypes&memoryKind))return false;
    // Omitting the timeline type tests binary semaphore support instead.
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
    VkPhysicalDeviceExternalSemaphoreInfo sem{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,&type};
    sem.handleType=semaphoreKind;
    VkExternalSemaphoreProperties properties{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    vkGetPhysicalDeviceExternalSemaphoreProperties(d.gpu,&sem,&properties);
    constexpr auto both=VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    return (properties.externalSemaphoreFeatures&both)==both&&(properties.compatibleHandleTypes&semaphoreKind);
}

void transfer(VkCommandBuffer cmd,VkBuffer buffer,uint32_t size,uint32_t family,Access write,bool release){
    ensure(cmd&&buffer&&write.stages&&write.access,"Empty external write scope");
    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcQueueFamilyIndex=release?family:VK_QUEUE_FAMILY_EXTERNAL;
    barrier.dstQueueFamilyIndex=release?VK_QUEUE_FAMILY_EXTERNAL:family;
    barrier.buffer=buffer;barrier.size=size;
    if(release){barrier.srcStageMask=write.stages;barrier.srcAccessMask=write.access;}
    else{barrier.dstStageMask=write.stages;barrier.dstAccessMask=write.access;}
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount=1;dep.pBufferMemoryBarriers=&barrier;
    vkCmdPipelineBarrier2(cmd,&dep);
}
}

Handles::~Handles(){
    for(size_t i=0;i<values.size();++i){
        auto h=values[i];
        if(h&&h!=INVALID_HANDLE_VALUE&&std::find(values.begin(),values.begin()+i,h)==values.begin()+i)
            CloseHandle(h);
    }
}
SharedBuffer::~SharedBuffer(){
    slot.reset();
    if(available)vkDestroySemaphore(device.dev,available,nullptr);
    if(consumed)vkDestroySemaphore(device.dev,consumed,nullptr);
    if(buffer)vkDestroyBuffer(device.dev,buffer,nullptr);
    if(allocation)vkFreeMemory(device.dev,allocation,nullptr);
}
bool SharedBuffer::supported(Device& d){return interoperable(d);}
std::shared_ptr<SharedBuffer> SharedBuffer::allocate(Device& d,uint32_t bytes){
    auto result=std::shared_ptr<SharedBuffer>(new SharedBuffer(d));
    result->create(bytes,nullptr,nullptr);
    return result;
}
std::shared_ptr<SharedBuffer> SharedBuffer::receive(Device& d,const wire::SharedBufferInfo& description,Handles handles){
    auto result=std::shared_ptr<SharedBuffer>(new SharedBuffer(d));
    result->create(description.capacityBytes,&description,&handles);
    return result;
}

void SharedBuffer::create(uint32_t bytes,const wire::SharedBufferInfo* incoming,const Handles* handles){
    ensure(bytes&&bytes%4==0&&bytes<=device.maxBufferSize&&bytes<=device.props.limits.maxStorageBufferRange,
           "Invalid shared buffer capacity");
    ensure(supported(device),"No external NT buffer or timeline support");
    VkPhysicalDeviceIDProperties identity{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&identity};
    vkGetPhysicalDeviceProperties2(device.gpu,&props);
    static_assert(sizeof(info.deviceUUID)==VK_UUID_SIZE&&sizeof(info.driverUUID)==VK_UUID_SIZE);
    std::memcpy(info.deviceUUID.data(),identity.deviceUUID,VK_UUID_SIZE);
    std::memcpy(info.driverUUID.data(),identity.driverUUID,VK_UUID_SIZE);
    info.capacityBytes=bytes;
    if(incoming){
        ensure(incoming->deviceUUID==info.deviceUUID&&incoming->driverUUID==info.driverUUID,
               "External allocation belongs to a different device or driver");
        ensure(handles,"Missing shared buffer handles");
        for(size_t i=0;i<handles->values.size();++i){
            auto value=handles->values[i];
            ensure(value&&value!=INVALID_HANDLE_VALUE,"Invalid NT handle");
            for(size_t j=0;j<i;++j)ensure(handles->values[j]!=value,"Duplicate NT handle");
        }
    }
    VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    external.handleTypes=memoryKind;
    VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,&external};
    create.size=bytes;create.usage=usage;create.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
    STUDIO_VK(vkCreateBuffer(device.dev,&create,nullptr,&buffer));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device.dev,buffer,&req);
    ensure(req.size>=bytes&&req.size<=device.maxMemoryAllocationSize&&req.size<=(1ull<<53)-1,
           "Invalid dedicated allocation size");
    info.allocationBytes=int64_t(req.size);
    VkPhysicalDeviceMemoryProperties types{};
    vkGetPhysicalDeviceMemoryProperties(device.gpu,&types);
    uint32_t mask=0;
    for(uint32_t i=0;i<types.memoryTypeCount;++i)
        if(types.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)mask|=1u<<i;
    mask&=req.memoryTypeBits;
    ensure(mask,"No device-local memory type for external storage");
    info.memoryTypeIndex=incoming?incoming->memoryTypeIndex:uint32_t(std::countr_zero(mask));
    ensure(info.memoryTypeIndex<32&&(mask&(1u<<info.memoryTypeIndex))&&(!incoming||*incoming==info),
           "Mismatched shared allocation requirements");

    // Always dedicated. Export and import use identical buffer create info
    // and the exporter-selected memory type for an opaque Win32 payload.
    VkExportMemoryAllocateInfo outgoing{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    outgoing.handleTypes=memoryKind;
    VkImportMemoryWin32HandleInfoKHR imported{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
    imported.handleType=memoryKind;
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.buffer=buffer;
    if(handles){imported.handle=handles->values[0];dedicated.pNext=&imported;}
    else dedicated.pNext=&outgoing;
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&dedicated};
    alloc.allocationSize=req.size;alloc.memoryTypeIndex=info.memoryTypeIndex;
    STUDIO_VK(vkAllocateMemory(device.dev,&alloc,nullptr,&allocation));
    STUDIO_VK(vkBindBufferMemory(device.dev,buffer,allocation,0));

    VkExportSemaphoreCreateInfo out{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    out.handleTypes=semaphoreKind;
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
    if(!handles)type.pNext=&out;
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
    auto timeline=[&](VkSemaphore& value,size_t index){
        STUDIO_VK(vkCreateSemaphore(device.dev,&semaphore,nullptr,&value));
        if(handles){
            VkImportSemaphoreWin32HandleInfoKHR get{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
            get.semaphore=value;get.handleType=semaphoreKind;get.handle=handles->values[index];
            auto load=proc<PFN_vkImportSemaphoreWin32HandleKHR>(device.dev,"vkImportSemaphoreWin32HandleKHR");
            STUDIO_VK(load(device.dev,&get));
        }
    };
    timeline(available,1);timeline(consumed,2);
    allocationId=serial.fetch_add(1,std::memory_order_relaxed)+1;
    if(handles)slot.emplace(device.graphQueue(),view(),available,consumed);
    // Vulkan does not consume NT handles. receive closes each reference
    // on return, including failure halfway through importing the pair.
}

Handles SharedBuffer::exportHandles()const{
    ensure(!slot,"A received slot cannot be exported again");
    auto send=proc<PFN_vkGetMemoryWin32HandleKHR>(device.dev,"vkGetMemoryWin32HandleKHR");
    auto signal=proc<PFN_vkGetSemaphoreWin32HandleKHR>(device.dev,"vkGetSemaphoreWin32HandleKHR");
    Handles result;
    VkMemoryGetWin32HandleInfoKHR info{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
    info.memory=allocation;info.handleType=memoryKind;
    STUDIO_VK(send(device.dev,&info,&result.values[0]));
    VkSemaphoreGetWin32HandleInfoKHR sem{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
    sem.handleType=semaphoreKind;sem.semaphore=available;
    STUDIO_VK(signal(device.dev,&sem,&result.values[1]));
    sem.semaphore=consumed;
    STUDIO_VK(signal(device.dev,&sem,&result.values[2]));
    return result;
}
BufferView SharedBuffer::view()const noexcept{
    return {buffer,0,info.capacityBytes,usage,{},allocationId};
}
Producer SharedBuffer::publish(resources::Version version,uint64_t value)const{
    ensure(slot&&version&&!version.revision&&value>slot->issued(),"Stale or unbound external buffer");
    return {{},{VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_WRITE_BIT},
            version.sequence,version.world,version.generation,ready(value),&*slot};
}
void SharedBuffer::acquire(VkCommandBuffer cmd,Access write)const{
    ensure(!slot,"Imported slots must acquire in the resource graph");
    transfer(cmd,buffer,info.capacityBytes,device.family,write,false);
}
void SharedBuffer::release(VkCommandBuffer cmd,Access write)const{
    ensure(!slot,"Imported slots must release in the resource graph");
    transfer(cmd,buffer,info.capacityBytes,device.family,write,true);
}
} // namespace studio::gpu::interop
