#include "ExternalMemory.hpp"
#include "../Allocations.hpp"
#include "../Device.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif

namespace studio::gpu::interop {
namespace {
void check(bool ok,const char* why){if(!ok)throw std::invalid_argument(why);}
#ifdef _WIN32
void compatible(VkExternalMemoryProperties p,VkExternalMemoryHandleTypeFlagBits memoryHandle){
    check((p.compatibleHandleTypes&memoryHandle)&&(p.externalMemoryFeatures&VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT),
          "External memory import unavailable for the declared usage");
}
void checkShape(Device& d,const Surface& shape,VkExternalMemoryHandleTypeFlagBits memoryHandle){
    if(!shape.format){
        check(shape.bytes&&shape.bytes<=d.maxBufferSize&&shape.usage,"Invalid shared buffer");
        VkPhysicalDeviceExternalBufferInfo b{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
        b.usage=shape.usage;b.handleType=memoryHandle;
        VkExternalBufferProperties props{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
        vkGetPhysicalDeviceExternalBufferProperties(d.gpu,&b,&props);
        compatible(props.externalMemoryProperties,memoryHandle);
        return;
    }
    VkPhysicalDeviceExternalImageFormatInfo ext{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
    ext.handleType=memoryHandle;
    VkPhysicalDeviceImageFormatInfo2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,&ext};
    info.format=shape.format;info.type=VK_IMAGE_TYPE_2D;
    info.usage=shape.usage;info.tiling=VK_IMAGE_TILING_OPTIMAL;
    VkExternalImageFormatProperties external{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 props{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,&external};
    const auto result=vkGetPhysicalDeviceImageFormatProperties2(d.gpu,&info,&props);
    check(result!=VK_ERROR_FORMAT_NOT_SUPPORTED,"External shared image format unavailable");
    STUDIO_VK(result);
    const auto& p=props.imageFormatProperties;
    check(shape.layers&&shape.layers<=p.maxArrayLayers&&shape.extent.width&&shape.extent.height&&
          shape.extent.width<=p.maxExtent.width&&shape.extent.height<=p.maxExtent.height&&
          (p.sampleCounts&VK_SAMPLE_COUNT_1_BIT),"External shared image shape unsupported");
    compatible(external.externalMemoryProperties,memoryHandle);
}
#endif
}

ExternalMemory::ExternalMemory(Device& d,std::span<const Surface> s,Transport kind):
    owner(d),transport(kind),shapes(s.begin(),s.end()){
#ifdef _WIN32
    memoryHandle=kind==Transport::OpaqueWin32?VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT:
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    fenceHandle=kind==Transport::OpaqueWin32?VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT:
        VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
    check(!s.empty()&&d.dev&&d.generation&&d.enabledCore.timelineSemaphore&&
          (kind==Transport::OpaqueWin32||vkGetDeviceProcAddr(d.dev,"vkGetMemoryWin32HandlePropertiesKHR"))&&
          vkGetDeviceProcAddr(d.dev,"vkImportSemaphoreWin32HandleKHR"),"Missing Win32 external memory or semaphore import");
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&id};
    vkGetPhysicalDeviceProperties2(d.gpu,&properties);
    check(id.deviceLUIDValid&&std::has_single_bit(id.deviceNodeMask),"Invalid Vulkan device LUID or node");
    std::memcpy(adapter.luid.data(),id.deviceLUID,VK_LUID_SIZE);
    std::memcpy(adapter.deviceUUID.data(),id.deviceUUID,VK_UUID_SIZE);
    std::memcpy(adapter.driverUUID.data(),id.driverUUID,VK_UUID_SIZE);
    adapter.mask=id.deviceNodeMask;adapter.device=d.generation;
    VkSemaphoreTypeCreateInfo timeline{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    timeline.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
    VkPhysicalDeviceExternalSemaphoreInfo info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,&timeline};
    info.handleType=fenceHandle;
    VkExternalSemaphoreProperties caps{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    vkGetPhysicalDeviceExternalSemaphoreProperties(d.gpu,&info,&caps);
    check((caps.compatibleHandleTypes&fenceHandle)&&(caps.externalSemaphoreFeatures&VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT),
          "External timeline import unavailable");
    for(auto& shape:shapes)checkShape(d,shape,memoryHandle);
#else
    throw std::invalid_argument("External queue memory service needs Win32");
#endif
}
ExternalMemory::~ExternalMemory(){
    for(auto f:fences)if(f)vkDestroySemaphore(owner.dev,f,nullptr);
    for(auto& a:allocations){
        if(a.image)vkDestroyImage(owner.dev,a.image,nullptr);
        if(a.buffer)vkDestroyBuffer(owner.dev,a.buffer,nullptr);
        if(a.memory)vkFreeMemory(owner.dev,a.memory,nullptr);
    }
}
void ExternalMemory::importHandles(std::span<void* const> objects,void* ready,void* returned,
                                   std::span<const uint32_t> types,std::span<const uint64_t> sizes){
#ifdef _WIN32
    const bool opaque=transport==Transport::OpaqueWin32;
    check(opaque?(types.size()==objects.size()&&sizes.size()==objects.size()):(types.empty()&&sizes.empty()),
          "External allocation metadata mismatch");
    check(allocations.empty()&&!objects.empty()&&objects.size()%shapes.size()==0,"Shared resource count");
    std::set<void*> handles;
    auto admit=[&](void* h){
        check(h&&h!=INVALID_HANDLE_VALUE&&handles.insert(h).second,"Aliased or invalid cross-queue handle");
    };
    admit(ready);admit(returned);
    for(auto h:objects)admit(h);
    auto dev=owner.dev;
    auto properties=reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(
        vkGetDeviceProcAddr(dev,"vkGetMemoryWin32HandlePropertiesKHR"));
    auto semaphore=reinterpret_cast<PFN_vkImportSemaphoreWin32HandleKHR>(
        vkGetDeviceProcAddr(dev,"vkImportSemaphoreWin32HandleKHR"));
    allocations.resize(objects.size());
    for(size_t i=0;i<objects.size();++i){
        const auto& shape=shapes[i%shapes.size()];
        auto& a=allocations[i];
        VkMemoryRequirements req{};
        if(shape.format){
            VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
            ext.handleTypes=memoryHandle;
            auto info=allocation::imageInfo(shape.extent,shape.format,shape.usage,shape.layers,1,VK_SAMPLE_COUNT_1_BIT);
            info.pNext=&ext;
            STUDIO_VK(vkCreateImage(dev,&info,nullptr,&a.image));
            vkGetImageMemoryRequirements(dev,a.image,&req);
        }else{
            VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
            ext.handleTypes=memoryHandle;
            auto info=allocation::bufferInfo(shape.bytes,shape.usage);
            info.pNext=&ext;
            STUDIO_VK(vkCreateBuffer(dev,&info,nullptr,&a.buffer));
            vkGetBufferMemoryRequirements(dev,a.buffer,&req);
        }
        uint32_t bits=req.memoryTypeBits;
        if(opaque){
            // vkGetMemoryWin32HandlePropertiesKHR cannot query opaque handles.
            check(types[i]<32&&sizes[i]==req.size,"Opaque allocation type or size mismatch");
            bits&=1u<<types[i];
        }else{
            VkMemoryWin32HandlePropertiesKHR p{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
            STUDIO_VK(properties(dev,memoryHandle,objects[i],&p));
            bits&=p.memoryTypeBits;
        }
        check(bits&&req.size&&req.size<=owner.maxMemoryAllocationSize&&total<=UINT64_MAX-req.size,
              "No compatible dedicated allocation for shared resource");
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.image=a.image;dedicated.buffer=a.buffer;
        VkImportMemoryWin32HandleInfoKHR external{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,&dedicated};
        external.handleType=memoryHandle;external.handle=objects[i];
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&external};
        info.memoryTypeIndex=uint32_t(std::countr_zero(bits));info.allocationSize=req.size;
        STUDIO_VK(vkAllocateMemory(dev,&info,nullptr,&a.memory));
        if(a.buffer)STUDIO_VK(vkBindBufferMemory(dev,a.buffer,a.memory,0));
        else STUDIO_VK(vkBindImageMemory(dev,a.image,a.memory,0));
        total+=req.size;
    }
    for(uint32_t i=0;i<2;++i){
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
        STUDIO_VK(vkCreateSemaphore(dev,&info,nullptr,&fences[i]));
        VkImportSemaphoreWin32HandleInfoKHR external{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
        external.semaphore=fences[i];external.handleType=fenceHandle;
        external.handle=i?returned:ready;
        STUDIO_VK(semaphore(dev,&external));
        uint64_t value{};
        STUDIO_VK(vkGetSemaphoreCounterValue(dev,fences[i],&value));
        check(!value,"Shared timeline already signaled");
    }
#else
    throw std::invalid_argument("External queue memory service needs Win32");
#endif
}
Resources::Mounted ExternalMemory::resource(uint32_t slot,uint32_t index,std::shared_ptr<const void> lease)const{
    const auto& spec=shapes.at(index);
    const auto& a=allocations.at(size_t(slot)*shapes.size()+index);
    return {owner.dev,a.buffer,a.image,spec.bytes,spec.usage,spec.format,spec.extent,spec.layers,std::move(lease)};
}
} // namespace studio::gpu::interop
