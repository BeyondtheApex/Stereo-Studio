#include "Device.hpp"
#include "Allocations.hpp"
#include "graph/Graph.hpp"
#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>
#ifdef _WIN32
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif

namespace studio {
Buffer::Buffer(Buffer&& b) noexcept { *this = std::move(b); }
Buffer& Buffer::operator=(Buffer&& b) noexcept {
    if(this==&b)return *this;
    clear();allocator=std::exchange(b.allocator,{});handle=std::exchange(b.handle,{});
    allocation=std::exchange(b.allocation,{});mapped=std::exchange(b.mapped,{});bytes=std::exchange(b.bytes,0);
    usage=std::exchange(b.usage,0);
    identity=std::exchange(b.identity,0);
    concurrent=std::exchange(b.concurrent,false);
    return *this;
}
Buffer::~Buffer(){clear();}
uint64_t Buffer::freshIdentity()noexcept{
    static std::atomic_uint64_t next{};
    return next.fetch_add(1,std::memory_order_relaxed)+1;
}
void Buffer::clear(){
    if(allocation)vmaDestroyBuffer(allocator,handle,allocation);
    handle={};mapped={};bytes=0;usage=0;allocation={};identity=0;concurrent=false;
}
void Buffer::write(const void* p,size_t count,size_t offset){
    if(!mapped||offset>bytes||count>bytes-offset)throw std::runtime_error("Host upload out of bounds");
    std::memcpy(static_cast<uint8_t*>(mapped)+offset,p,count);
    STUDIO_VK(vmaFlushAllocation(allocator,allocation,offset,count));
}
void Buffer::invalidate(VkDeviceSize offset,VkDeviceSize size){
    if(!mapped||offset>=bytes||(size!=VK_WHOLE_SIZE&&(!size||size>bytes-offset)))
        throw std::invalid_argument("Host readback out of bounds");
    STUDIO_VK(vmaInvalidateAllocation(allocator,allocation,offset,size));
}
Image::Image(Image&& other) noexcept { *this = std::move(other); }
Image& Image::operator=(Image&& x) noexcept {
    if(this==&x)return *this;
    clear();
    allocator=std::exchange(x.allocator,{});handle=std::exchange(x.handle,{});
    device=x.device;allocation=std::exchange(x.allocation,{});view=std::exchange(x.view,{});
    extent=x.extent;format=x.format;aspect=x.aspect;layout=x.layout;layers=x.layers;mips=x.mips;shape=x.shape;
    usage=std::exchange(x.usage,{});samples=x.samples;
    slices.swap(x.slices);
    return *this;
}
Image::~Image(){clear();}
void Image::clear(){
    for(auto slice:slices)vkDestroyImageView(device,slice,nullptr);
    slices.clear();
    if(view)vkDestroyImageView(device,view,nullptr);
    if(allocation)vmaDestroyImage(allocator,handle,allocation);
    allocation={};view={};handle={};usage={};layout=VK_IMAGE_LAYOUT_UNDEFINED;
}
struct Access { VkPipelineStageFlags2 stage; VkAccessFlags2 access; };
static Access usage(VkImageLayout layout){
    using L=VkImageLayout;
    switch(layout){
    case L::VK_IMAGE_LAYOUT_UNDEFINED:
    case L::VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:return {VK_PIPELINE_STAGE_2_NONE,0};
    case L::VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
    case L::VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL:
    case L::VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:return {
        // Resolving depth at the end of dynamic rendering also executes in
        // COLOR_ATTACHMENT_OUTPUT. Account for that write before sampling Z.
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT|
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT};
    case L::VK_IMAGE_LAYOUT_GENERAL:return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    case L::VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:return {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
    case L::VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_READ_BIT};
    case L::VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT};
    default:return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_WRITE_BIT|VK_ACCESS_2_MEMORY_READ_BIT};
    }
}
void transition(VkCommandBuffer cmd,VkImage image,VkImageAspectFlags aspect,VkImageLayout oldLayout,VkImageLayout newLayout,
                uint32_t layers,uint32_t mips,uint32_t baseMip){
    auto src=usage(oldLayout),dst=usage(newLayout);
    // Chain the acquire semaphore's COLOR_ATTACHMENT_OUTPUT wait into the
    // layout change. A NONE source scope above would allow an early write.
    if((oldLayout==VK_IMAGE_LAYOUT_PRESENT_SRC_KHR||oldLayout==VK_IMAGE_LAYOUT_UNDEFINED)
        &&newLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
        src.stage=VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask=src.stage;b.srcAccessMask=src.access;
    b.dstStageMask=dst.stage;b.dstAccessMask=dst.access;
    b.oldLayout=oldLayout;b.newLayout=newLayout;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.image=image;b.subresourceRange={aspect,baseMip,mips,0,layers};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};dep.imageMemoryBarrierCount=1;dep.pImageMemoryBarriers=&b;
    vkCmdPipelineBarrier2(cmd,&dep);
}
void Image::to(VkCommandBuffer cmd,VkImageLayout next){
    transition(cmd,handle,aspect,layout,next,layers,mips);
    layout=next;
}
static VKAPI_ATTR VkBool32 VKAPI_CALL vkMessage(VkDebugUtilsMessageSeverityFlagBitsEXT lvl,VkDebugUtilsMessageTypeFlagsEXT type,
       const VkDebugUtilsMessengerCallbackDataEXT* msg,void* data){
    auto& vk=*static_cast<Device*>(data);
    if((type&VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT)&&!(type&(VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT))
       &&!(lvl&VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)) {
        if(++vk.loaderMessages<=8) std::fprintf(stderr,"[Loader] %s\n",msg->pMessage);
        return VK_FALSE;
    }
    auto& n=(lvl&VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)?vk.validationErrors:vk.validationWarnings;
    if(++n<=30)std::fprintf(stderr,"[Vulkan] %s\n",msg->pMessage);
    return VK_FALSE;
}
gpu::Queue Device::graphQueue()const noexcept{
    return {dev,queue,family,bool(raySupport),raySupport&&raySupport->trace,raySupport&&raySupport->queries,
            peer?peer->handle:VkQueue{},
            peer?peer->family:VK_QUEUE_FAMILY_IGNORED,false,bool(meshSupport)};
}
gpu::Queue Device::computeQueue()const noexcept{
    if(!peer||!peer->completion)return {};
    return {dev,peer->handle,peer->family,bool(raySupport),raySupport&&raySupport->trace,
            raySupport&&raySupport->queries,queue,family,peer->family!=family,bool(meshSupport)&&peer->family==family};
}
bool Device::owns(const gpu::Queue& q)const noexcept{
    const auto selected=q.handle==queue?graphQueue():computeQueue();
    return q.sameQueue(selected)&&(!q.peer||q.peer==selected.peer)&&q.computeOnly==selected.computeOnly&&
           (!q.peer||q.peerFamily==selected.peerFamily||
            (q.peerFamily==VK_QUEUE_FAMILY_IGNORED&&selected.peerFamily==q.family))&&
           (!q.accelerationStructure||selected.accelerationStructure)&&(!q.rayQuery||selected.rayQuery)&&
           (!q.rayTracingPipeline||selected.rayTracingPipeline)&&(!q.meshShader||selected.meshShader);
}
void Device::init(const DeviceBootstrap& boot,bool validation,uint32_t index,int version,
                  bool requestRayQuery,bool requestProducerQueue){
    outcome={};
    uint32_t loader=0;STUDIO_VK(vkEnumerateInstanceVersion(&loader));
    api=version==14?VK_API_VERSION_1_4:VK_API_VERSION_1_3;
    ensure(loader>=api,"Vulkan loader does not meet requested API");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName="Stereo Studio";app.pEngineName="Stereo Studio";app.apiVersion=api;
    auto extensions=boot.instanceExtensions;
    const bool wsi=!boot.surfaces.empty();
    VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instanceInfo.pApplicationInfo=&app;
    const char* layer="VK_LAYER_KHRONOS_validation";
    VkValidationFeatureEnableEXT feature=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT val{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    val.enabledValidationFeatureCount=1;val.pEnabledValidationFeatures=&feature;
    VkDebugUtilsMessengerCreateInfoEXT debug{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    debug.messageSeverity=VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    debug.messageType=VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debug.pfnUserCallback=vkMessage;debug.pUserData=this;
    auto has=[](const auto& list,const char* extension){
        return std::ranges::any_of(list,[&](auto& e){return std::strcmp(e.extensionName,extension)==0;});
    };
    uint32_t extCount=0;STUDIO_VK(vkEnumerateInstanceExtensionProperties(nullptr,&extCount,nullptr));
    std::vector<VkExtensionProperties> available(extCount);
    STUDIO_VK(vkEnumerateInstanceExtensionProperties(nullptr,&extCount,available.data()));
    available.resize(extCount);
    if(wsi){
        // Instance support can cover multiple drivers. Choose the common
        // spelling only after the host has selected an adapter.
        ensure(has(available,VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME),
               "Desktop presentation requires VK_KHR_get_surface_capabilities2");
        extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
        for(auto name:{VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME,VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME})
            if(has(available,name))extensions.push_back(name);
    }
    const bool debugUtils=has(available,VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if(debugUtils)
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if(validation){
        extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
        if(debugUtils)val.pNext=&debug;
        instanceInfo.pNext=&val;
        instanceInfo.ppEnabledLayerNames=&layer;instanceInfo.enabledLayerCount=1;
    }
    instanceInfo.ppEnabledExtensionNames=extensions.data();instanceInfo.enabledExtensionCount=uint32_t(extensions.size());
    if(boot.createInstance)boot.createInstance(instanceInfo,instance);else STUDIO_VK(vkCreateInstance(&instanceInfo,nullptr,&instance));
    if(validation&&debugUtils){
        auto create=reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance,"vkCreateDebugUtilsMessengerEXT"));
        ensure(create!=nullptr,"Missing debug extension");STUDIO_VK(create(instance,&debug,nullptr,&messenger));
    }
    // Keep all temporary surfaces private until the queue, allocator and
    // command pool are ready. Failed startup releases them before the instance.
    struct Pending {
        VkInstance instance;
        std::vector<VkSurfaceKHR> handles;
        ~Pending(){for(auto s:handles)if(s)vkDestroySurfaceKHR(instance,s,nullptr);}
    } pending{instance,{}};
    pending.handles.reserve(boot.surfaces.size());
    for(const auto& target:boot.surfaces){
        ensure(target.destination&&!*target.destination&&target.create,"Invalid presentation target");
        for(size_t i=0;i<pending.handles.size();++i)
            ensure(boot.surfaces[i].destination!=target.destination,"Duplicate presentation destination");
        pending.handles.push_back(target.create(instance));
        ensure(pending.handles.back(),"Failed to create a presentation surface");
    }
    uint32_t n=0;
    STUDIO_VK(vkEnumeratePhysicalDevices(instance,&n,nullptr));
    std::vector<VkPhysicalDevice> adapters(n);
    STUDIO_VK(vkEnumeratePhysicalDevices(instance,&n,adapters.data()));
    ensure(!adapters.empty(),"No Vulkan device");
    if(boot.physicalDevice){
        gpu=boot.physicalDevice(instance);
        ensure(std::ranges::find(adapters,gpu)!=adapters.end(),"Host selected an unknown physical device");
    }
    else if(index!=UINT32_MAX){ensure(index<n,"Invalid GPU index");gpu=adapters[index];}
    else {
        gpu=adapters.front();
        for(auto a:adapters){
            VkPhysicalDeviceProperties test{};vkGetPhysicalDeviceProperties(a,&test);
            if(test.deviceType==VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU && test.apiVersion>=api){gpu=a;break;}
        }
    }
    vkGetPhysicalDeviceProperties(gpu,&props);
    ensure(props.apiVersion>=api,"GPU does not support requested Vulkan version");
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,nullptr);
    std::vector<VkQueueFamilyProperties> qps(n);vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,qps.data());
    for(family=0;family<n;++family){
        VkBool32 present=VK_TRUE;
        for(auto surface:pending.handles){
            STUDIO_VK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu,family,surface,&present));
            if(!present)break;
        }
        if(present&&(qps[family].queueFlags&3)==3)break;
    }
    ensure(family<n,"Missing unified graphics+compute queue for all requested outputs");timestampBits=qps[family].timestampValidBits;
    VkPhysicalDeviceMaintenance3Properties memory{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
    if(boot.images.updateAfterBind)memory.pNext=&indexingLimits;
    VkPhysicalDeviceMaintenance4Properties buffers{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES,&memory};
    VkPhysicalDeviceMultiviewProperties limit{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES,&buffers};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&limit};
    vkGetPhysicalDeviceProperties2(gpu,&p2);
    maxMemoryAllocationSize=memory.maxMemoryAllocationSize;
    maxBufferSize=std::min(buffers.maxBufferSize,maxMemoryAllocationSize);
    maxMultiviewViewCount=limit.maxMultiviewViewCount;
    maxMultiviewInstanceIndex=limit.maxMultiviewInstanceIndex;
    ensure(maxMultiviewViewCount>=2,"Two Vulkan views required");
    VkPhysicalDeviceMultiviewFeatures mv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
    constexpr std::array rayExtensions{VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                                       VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    VkPhysicalDeviceRayQueryFeaturesKHR query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR trace{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR accel{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceMeshShaderFeaturesEXT mesh{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
    auto timing=CalibratedClock::None;
    VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR present{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR};
    const char* presentationExtension{};
#ifdef _WIN32
    bool externalBuffers=false;
#endif
    {
        uint32_t count{};
        STUDIO_VK(vkEnumerateDeviceExtensionProperties(gpu,nullptr,&count,nullptr));
        std::vector<VkExtensionProperties> supported(count);
        STUDIO_VK(vkEnumerateDeviceExtensionProperties(gpu,nullptr,&count,supported.data()));
        supported.resize(count);
#ifdef _WIN32
        externalBuffers=has(supported,VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME)&&
                        has(supported,VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
#endif
        if(timestampBits)timing=chooseCalibratedClock(supported);
        if((requestRayQuery||boot.rayTracing)&&std::ranges::all_of(rayExtensions,[&](auto name){return has(supported,name);})){
            if(requestRayQuery&&has(supported,VK_KHR_RAY_QUERY_EXTENSION_NAME))accel.pNext=&query;
            if(boot.rayTracing&&has(supported,VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME)){
                trace.pNext=accel.pNext;accel.pNext=&trace;
            }
            mv.pNext=&accel;
        }
        if((boot.mesh.mesh||boot.mesh.task||boot.mesh.multiview)&&has(supported,VK_EXT_MESH_SHADER_EXTENSION_NAME)){
            mesh.pNext=mv.pNext;mv.pNext=&mesh;
        }
        if(wsi){
            if(has(available,VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME)&&
               has(supported,VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
                presentationExtension=VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
            else if(has(available,VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME)&&
                    has(supported,VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
                presentationExtension=VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
            ensure(presentationExtension,"Desktop presentation requires KHR or EXT swapchain_maintenance1");
            present.pNext=mv.pNext;mv.pNext=&present;
        }
    }
    VkPhysicalDeviceShaderDrawParametersFeatures draw{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,&mv};
    VkPhysicalDeviceVulkan12Features core12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,&draw};
    VkPhysicalDeviceDynamicRenderingFeatures dr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,&core12};
    VkPhysicalDeviceSynchronization2Features syn{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,&dr};
    VkPhysicalDeviceFeatures2 cap{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&syn};
    vkGetPhysicalDeviceFeatures2(gpu,&cap);
    const auto declared=[&]{
        return CoreFeatures{bool(core12.timelineSemaphore),bool(syn.synchronization2),
                            bool(mv.multiview),bool(dr.dynamicRendering)};
    };
    supportedCore=declared();
    ensure(supportedCore.multiview,"Required Vulkan feature missing: multiview");
    ensure(supportedCore.dynamicRendering,"Required Vulkan feature missing: dynamic rendering");
    ensure(supportedCore.timelineSemaphore,"Required Vulkan feature missing: timeline semaphores");
    ensure(supportedCore.synchronization2,"Required Vulkan feature missing: synchronization2");
    mv.multiviewGeometryShader=mv.multiviewTessellationShader=VK_FALSE;
    VkPhysicalDeviceFeatures base{};base.samplerAnisotropy=cap.features.samplerAnisotropy;
    anisotropy=base.samplerAnisotropy!=0;
    images.cubeArray=boot.images.cubeArray&&cap.features.imageCubeArray;
    base.imageCubeArray=images.cubeArray;
    images.compressedBC=boot.images.compressedBC&&cap.features.textureCompressionBC;
    images.extendedStorage=boot.images.extendedStorage&&cap.features.shaderStorageImageExtendedFormats;
    base.textureCompressionBC=images.compressedBC;
    base.shaderStorageImageExtendedFormats=images.extendedStorage;
    arithmetic.float16=boot.arithmetic.float16&&core12.shaderFloat16;
    arithmetic.int16=boot.arithmetic.int16&&cap.features.shaderInt16;
    base.shaderInt16=arithmetic.int16;
    base.multiDrawIndirect=cap.features.multiDrawIndirect;
    base.independentBlend=cap.features.independentBlend;
    independentBlend=base.independentBlend!=0;
    base.drawIndirectFirstInstance=cap.features.drawIndirectFirstInstance;
    base.fullDrawIndexUint32=cap.features.fullDrawIndexUint32;
    sampledImageIndexing=(boot.sampledImageIndexing||boot.images.runtimeArrays)&&core12.descriptorIndexing&&
        core12.shaderSampledImageArrayNonUniformIndexing&&cap.features.shaderSampledImageArrayDynamicIndexing;
    base.shaderSampledImageArrayDynamicIndexing=sampledImageIndexing;
    images.runtimeArrays=sampledImageIndexing&&boot.images.runtimeArrays&&core12.runtimeDescriptorArray;
    images.variableDescriptors=images.runtimeArrays&&boot.images.variableDescriptors&&core12.descriptorBindingVariableDescriptorCount;
    images.partiallyBound=images.runtimeArrays&&boot.images.partiallyBound&&core12.descriptorBindingPartiallyBound;
    images.updateAfterBind=images.runtimeArrays&&boot.images.updateAfterBind&&core12.descriptorBindingSampledImageUpdateAfterBind;
    const auto countSupport=core12.drawIndirectCount;
    const bool structure=accel.accelerationStructure&&core12.bufferDeviceAddress;
    const bool queries=structure&&query.rayQuery;
    const bool pipelines=structure&&trace.rayTracingPipeline;
    const bool indirect=pipelines&&trace.rayTracingPipelineTraceRaysIndirect;
    mv.pNext=nullptr;
    // Only request the features actually used. Inline queries do not need
    // ray tracing shader groups, indirect builds or descriptor indexing.
    shaderDrawParameters=draw.shaderDrawParameters!=0;
    core12={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,&draw};
    core12.timelineSemaphore=VK_TRUE;
    core12.shaderFloat16=arithmetic.float16;
    core12.drawIndirectCount=countSupport;
    // A fixed initialized table needs no runtime descriptor features.
    core12.runtimeDescriptorArray=images.runtimeArrays;
    core12.descriptorBindingVariableDescriptorCount=images.variableDescriptors;
    core12.descriptorBindingPartiallyBound=images.partiallyBound;
    core12.descriptorBindingSampledImageUpdateAfterBind=images.updateAfterBind;
    core12.descriptorIndexing=sampledImageIndexing;
    core12.shaderSampledImageArrayNonUniformIndexing=sampledImageIndexing;
    if(queries||pipelines){
        core12.bufferDeviceAddress=VK_TRUE;
        accel={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
        accel.accelerationStructure=VK_TRUE;
        if(queries)accel.pNext=&query;
        if(pipelines){
            trace={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR,accel.pNext};
            trace.rayTracingPipeline=VK_TRUE;
            trace.rayTracingPipelineTraceRaysIndirect=indirect;
            accel.pNext=&trace;
        }
        mv.pNext=&accel;
    }
    if(mesh.meshShader){
        mesh.taskShader=mesh.taskShader&&boot.mesh.task;
        mesh.multiviewMeshShader=mesh.multiviewMeshShader&&boot.mesh.multiview;
        mesh.meshShaderQueries=mesh.primitiveFragmentShadingRateMeshShader=VK_FALSE;
        mesh.pNext=mv.pNext;mv.pNext=&mesh;
    }
    if(wsi){
        ensure(present.swapchainMaintenance1,"Desktop presentation requires swapchainMaintenance1");
        present.pNext=mv.pNext;mv.pNext=&present;
    }
    drawFeatures={base.multiDrawIndirect!=0,countSupport!=0,base.drawIndirectFirstInstance!=0,
                  base.fullDrawIndexUint32!=0};
    constexpr float priorities[]{1.f,1.f};
    VkDeviceQueueCreateInfo queues[2]{{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO},
                                      {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}};
    auto& q=queues[0];
    q.queueFamilyIndex=family;q.queueCount=1;q.pQueuePriorities=priorities;
    std::vector<const char*> deviceExt;
    if(mesh.meshShader)deviceExt.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
    if(const auto* extension=calibratedClockExtension(timing))deviceExt.push_back(extension);
    using ComputeQueue=DeviceBootstrap::ComputeQueue;
    if(boot.computeQueue==ComputeQueue::Dedicated){
        for(uint32_t i=0;i<qps.size();++i){
            const auto flags=qps[i].queueFlags;
            if(qps[i].queueCount&&(flags&VK_QUEUE_COMPUTE_BIT)&&!(flags&VK_QUEUE_GRAPHICS_BIT)){
                queues[1].queueFamilyIndex=i;
                queues[1].queueCount=1;
                queues[1].pQueuePriorities=priorities;
                break;
            }
        }
    }else if((requestProducerQueue||boot.computeQueue==ComputeQueue::SameFamily)&&qps[family].queueCount>=2)
        q.queueCount=2;
    if(wsi){
        deviceExt.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        deviceExt.push_back(presentationExtension);
    }
    if(queries||pipelines)deviceExt.insert(deviceExt.end(),rayExtensions.begin(),rayExtensions.end());
    if(queries)deviceExt.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
    if(pipelines)deviceExt.push_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
#ifdef _WIN32
    if(externalBuffers){
        deviceExt.push_back(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
        deviceExt.push_back(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
    }
#endif
    VkDeviceCreateInfo dinfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,&syn};
    dinfo.queueCreateInfoCount=queues[1].queueCount?2:1;dinfo.pQueueCreateInfos=queues;dinfo.pEnabledFeatures=&base;
    dinfo.enabledExtensionCount=uint32_t(deviceExt.size());dinfo.ppEnabledExtensionNames=deviceExt.data();
    enabledCore={};
    if(boot.createDevice){
        boot.createDevice(gpu,dinfo,dev);
        // Vulkan has no query for the feature list already enabled on a logical
        // device. Confirm the host's declaration before the first use instead.
        const auto contains=[&](const void* feature){
            auto p=static_cast<const VkBaseInStructure*>(dinfo.pNext);
            for(unsigned i=0;p&&i<64;++i,p=p->pNext)if(p==feature)return true;
            return false;
        };
        ensure(dev&&contains(&syn)&&contains(&dr)&&contains(&core12)&&contains(&mv)&&declared().complete(),
               "Device creator removed a required Vulkan feature declaration");
        ensure((!arithmetic.float16||core12.shaderFloat16)&&
               (!arithmetic.int16||(dinfo.pEnabledFeatures==&base&&base.shaderInt16)),
               "Device creator removed a requested 16-bit arithmetic feature");
    }else STUDIO_VK(vkCreateDevice(gpu,&dinfo,nullptr,&dev));
    if(debugUtils)debugLabels.load(dev);
    if(mesh.meshShader){
        auto support=std::make_unique<gpu::MeshSupport>();
        support->device=dev;
        support->enabled={true,bool(mesh.taskShader),bool(mesh.multiviewMeshShader)};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&support->limits};
        vkGetPhysicalDeviceProperties2(gpu,&properties);
        support->draw=reinterpret_cast<PFN_vkCmdDrawMeshTasksEXT>(vkGetDeviceProcAddr(dev,"vkCmdDrawMeshTasksEXT"));
        support->indirect=reinterpret_cast<PFN_vkCmdDrawMeshTasksIndirectEXT>(vkGetDeviceProcAddr(dev,"vkCmdDrawMeshTasksIndirectEXT"));
        ensure(support->draw&&support->indirect,"Missing enabled mesh shader commands");
        meshSupport=std::move(support);
    }
    enabledCore=declared();
    static std::atomic_uint64_t generations{};
    generation=generations.fetch_add(1,std::memory_order_relaxed)+1;
    vkGetDeviceQueue(dev,family,0,&queue);
    calibratedClock=timing;
    if(q.queueCount>1||queues[1].queueCount){
        peer=std::make_unique<ProducerQueue>();
        peer->family=queues[1].queueCount?queues[1].queueFamilyIndex:family;
        peer->timestampBits=qps[peer->family].timestampValidBits;
        vkGetDeviceQueue(dev,peer->family,peer->family==family?1:0,&peer->handle);
        ensure(peer->handle&&peer->handle!=queue,"Missing requested producer queue");
    }
    if(requestProducerQueue)std::printf("gpu_producer family=%u available=%u separate=%u\n",
        family,qps[family].queueCount,uint32_t(producerQueue()!=queue));
    traceSubmissions=std::getenv("STUDIO_SUBMISSION_TRACE")!=nullptr;
    if(traceSubmissions)std::printf("capability_device api=%u creator=%s required=timeline,sync2,multiview,dynamicRendering "
        "supported=%u,%u,%u,%u enabled=%u,%u,%u,%u multiview_limit=%u storage_limit=%u timestamp_bits=%u\n",api,
        boot.createDevice?"host":"engine",unsigned(supportedCore.timelineSemaphore),unsigned(supportedCore.synchronization2),
        unsigned(supportedCore.multiview),unsigned(supportedCore.dynamicRendering),
        unsigned(enabledCore.timelineSemaphore),unsigned(enabledCore.synchronization2),unsigned(enabledCore.multiview),
        unsigned(enabledCore.dynamicRendering),maxMultiviewViewCount,props.limits.maxStorageBufferRange,timestampBits);
    if(traceSubmissions&&wsi)std::printf("gpu_wsi extension=%s present_fences=1\n",presentationExtension);
    waitFailure.store(VK_SUCCESS,std::memory_order_release);
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
    STUDIO_VK(vkCreateSemaphore(dev,&semaphore,nullptr,&completion));
    if(peer&&boot.computeQueue!=ComputeQueue::Disabled)
        STUDIO_VK(vkCreateSemaphore(dev,&semaphore,nullptr,&peer->completion));
    submittedValue=0;completedValue=0;
    VmaAllocatorCreateInfo va{};va.instance=instance;va.device=dev;va.physicalDevice=gpu;va.vulkanApiVersion=api;
    if(queries||pipelines){
        auto support=std::make_unique<studio::gpu::RaySupport>();
        support->device=dev;
        support->queries=queries;
        if(pipelines)support->limits.pNext=&support->traceLimits;
        VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&support->limits};
        vkGetPhysicalDeviceProperties2(gpu,&props2);
        auto load=[&]<class T>(T& fn,const char* name){
            fn=reinterpret_cast<T>(vkGetDeviceProcAddr(dev,name));
            ensure(fn!=nullptr,name);
        };
        load(support->create,"vkCreateAccelerationStructureKHR");
        load(support->destroy,"vkDestroyAccelerationStructureKHR");
        load(support->sizes,"vkGetAccelerationStructureBuildSizesKHR");
        load(support->build,"vkCmdBuildAccelerationStructuresKHR");
        load(support->writeProperties,"vkCmdWriteAccelerationStructuresPropertiesKHR");
        load(support->copy,"vkCmdCopyAccelerationStructureKHR");
        load(support->address,"vkGetAccelerationStructureDeviceAddressKHR");
        if(pipelines){
            load(support->pipelines,"vkCreateRayTracingPipelinesKHR");
            load(support->handles,"vkGetRayTracingShaderGroupHandlesKHR");
            load(support->stackSize,"vkGetRayTracingShaderGroupStackSizeKHR");
            load(support->setStack,"vkCmdSetRayTracingPipelineStackSizeKHR");
            load(support->trace,"vkCmdTraceRaysKHR");
            if(indirect)load(support->indirect,"vkCmdTraceRaysIndirectKHR");
        }
        raySupport=std::move(support);
        va.flags|=VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    }
    STUDIO_VK(vmaCreateAllocator(&va,&allocator));
    mappedPool.init(allocator);
    VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};ci.queueFamilyIndex=family;ci.flags=VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    STUDIO_VK(vkCreateCommandPool(dev,&ci,nullptr,&temporary));
    std::printf("device=%s driver=0x%x Vulkan=1.%u multiview=%u graphics_family=%u timestamps=%u validation=%d\n",
        props.deviceName,props.driverVersion,VK_API_VERSION_MINOR(api),maxMultiviewViewCount,family,timestampBits,int(validation));
    const auto* enabledClock=calibratedClockExtension(calibratedClock);
    std::printf("calibrated_timestamps=%s bits=%u period_ns=%.9g\n",
                enabledClock?enabledClock:"none",timestampBits,props.limits.timestampPeriod);
    presentationEnabled=wsi;
    for(size_t i=0;i<pending.handles.size();++i)
        *boot.surfaces[i].destination=std::exchange(pending.handles[i],VkSurfaceKHR{});
}
namespace {
uint64_t nowNs()noexcept{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
}
// Diagnostic endpoints only. Do not run calibration in a render or solver task.
Calibration Device::sampleClock()const{
    if(calibratedClock==CalibratedClock::None||!timestampBits)return {};
    const bool khr=calibratedClock==CalibratedClock::KHR;
    const auto domains=reinterpret_cast<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR>(
        vkGetInstanceProcAddr(instance,khr?"vkGetPhysicalDeviceCalibrateableTimeDomainsKHR":
                                          "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"));
    const auto read=reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(
        vkGetDeviceProcAddr(dev,khr?"vkGetCalibratedTimestampsKHR":"vkGetCalibratedTimestampsEXT"));
    if(!domains||!read)return {};
    uint32_t count{};
    STUDIO_VK(domains(gpu,&count,nullptr));
    std::vector<VkTimeDomainKHR> available(count);
    STUDIO_VK(domains(gpu,&count,available.data()));
    available.resize(count);
#ifdef _WIN32
    constexpr auto host=VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;
    LARGE_INTEGER frequency{};
    if(!QueryPerformanceFrequency(&frequency)||frequency.QuadPart<=0)return {};
    const auto hz=uint64_t(frequency.QuadPart);
#else
    constexpr auto host=VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
    constexpr uint64_t hz=1'000'000'000;
#endif
    const VkCalibratedTimestampInfoKHR points[]={
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR,nullptr,VK_TIME_DOMAIN_DEVICE_KHR},
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR,nullptr,host}};
    for(const auto& point:points)
        if(std::ranges::find(available,point.timeDomain)==available.end())return {};
    Calibration best{};
    for(unsigned i=0;i<16;++i){
        uint64_t values[2],bound;
        const auto start=nowNs();
        STUDIO_VK(read(dev,2,points,values,&bound));
        const auto end=nowNs();
        if(!i||bound<best.deviation)best={values[0],values[1],hz,bound,start,end};
    }
    return best;
}

uint64_t Device::recordStart()const noexcept{return traceSubmissions?nowNs():0;}
bool Device::issued(gpu::TimelinePoint point)const noexcept{
    return point&&(point.timeline==completion?point.value<=latest():
        peer&&point.timeline==peer->completion&&point.value<=peer->submitted.load(std::memory_order_acquire));
}
namespace {
using Operations=std::span<const VkSemaphoreSubmitInfo>;
bool validSemaphores(const QueueBatch& batch,VkSemaphore completion,VkSemaphore otherTimeline,
                     Operations dependencies,Operations releases){
    const auto valid=[&](const VkSemaphoreSubmitInfo& op){
        return op.sType==VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO&&!op.pNext&&!op.deviceIndex&&
               op.semaphore&&op.semaphore!=completion&&op.semaphore!=otherTimeline&&op.stageMask;
    };
    if((batch.wait.semaphore&&!valid(batch.wait))||(batch.signal.semaphore&&!valid(batch.signal))||
       (batch.wait.semaphore&&batch.wait.semaphore==batch.signal.semaphore&&batch.signal.value<=batch.wait.value))
        return false;
    const auto contains=[](Operations list,VkSemaphore semaphore){
        return std::ranges::find(list,semaphore,&VkSemaphoreSubmitInfo::semaphore)!=list.end();
    };
    // Never collapse WSI waits: each successful acquire owns one binary
    // signal. Reject aliases before consuming either an image or a lease.
    const auto unique=[&](Operations list,Operations other,bool timeline=false){
        for(size_t i=0;i<list.size();++i){
            const auto& op=list[i];
            if(!valid(op)||bool(op.value)!=timeline||op.semaphore==batch.wait.semaphore||
               op.semaphore==batch.signal.semaphore||contains(list.first(i),op.semaphore)||
               contains(other,op.semaphore)||(timeline&&(contains(batch.binaryWaits,op.semaphore)||
               contains(batch.binarySignals,op.semaphore))))return false;
        }
        return true;
    };
    if(!unique(batch.binaryWaits,{})||!unique(batch.binarySignals,batch.binaryWaits)||
       !unique(batch.timelineWaits,{},true)||!unique(batch.timelineSignals,batch.timelineWaits,true)||
       (otherTimeline&&contains(releases,otherTimeline)))
        return false;
    for(auto group:{dependencies,releases})for(const auto& op:group){
        if(op.semaphore==completion||op.semaphore==batch.signal.semaphore||op.semaphore==batch.wait.semaphore||
           contains(batch.binaryWaits,op.semaphore)||contains(batch.binarySignals,op.semaphore)||
           contains(batch.timelineWaits,op.semaphore)||contains(batch.timelineSignals,op.semaphore))
            return false;
    }
    return true;
}
} // namespace
VkResult Device::submit(const QueueBatch& batch,gpu::TimelinePoint& out,VkFence diagnostic)noexcept{
    const auto selected=batch.graph?batch.graph->queue():graphQueue();
    if(batch.graph&&(!owns(selected)||!batch.graph->accepts(batch.command)))
        return VK_ERROR_INITIALIZATION_FAILED;
    const bool secondary=selected.handle!=queue;
    const auto timeline=secondary?peer->completion:completion;
    const auto otherTimeline=secondary?completion:peer?peer->completion:VkSemaphore{};
    auto& serial=secondary?peer->submitted:submittedValue;
    Operations dependencies,releases;
    if(batch.graph){
        dependencies=batch.graph->dependencies();
        if(!dependencies.empty())releases=batch.graph->returns();
    }
    const bool oneWait=batch.wait.semaphore!=VK_NULL_HANDLE;
    const bool oneSignal=batch.signal.semaphore!=VK_NULL_HANDLE;
    if(batch.binaryWaits.size()>UINT32_MAX||batch.binarySignals.size()>UINT32_MAX||
       batch.timelineWaits.size()>UINT32_MAX||batch.timelineSignals.size()>UINT32_MAX||
       dependencies.size()>UINT32_MAX||releases.size()>UINT32_MAX)
        return VK_ERROR_TOO_MANY_OBJECTS;
    const size_t waitCount=batch.binaryWaits.size()+batch.timelineWaits.size()+oneWait;
    const size_t signalCount=batch.binarySignals.size()+batch.timelineSignals.size()+oneSignal;
    if(waitCount+dependencies.size()>UINT32_MAX||1+signalCount+releases.size()>UINT32_MAX)
        return VK_ERROR_TOO_MANY_OBJECTS;
    if(!timeline||(!batch.command&&!waitCount)||!validSemaphores(batch,timeline,otherTimeline,dependencies,releases))
        return VK_ERROR_INITIALIZATION_FAILED;
    if(otherTimeline)for(const auto& wait:dependencies)
        if(wait.semaphore==otherTimeline&&!issued({wait.semaphore,wait.value}))return VK_ERROR_INITIALIZATION_FAILED;

    VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    command.commandBuffer=batch.command;command.deviceMask=1;
    VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    if(batch.command){info.commandBufferInfoCount=1;info.pCommandBufferInfos=&command;}
    const bool transfers=!releases.empty();
    const bool multiple=waitCount>1||signalCount>1;
    VkSemaphoreSubmitInfo local[16];
    auto* signals=local;
    if(!multiple){
        // Graph has reserved slots for the completion and a single extra
        // operation in each direction. Keep the original no-copy path.
        const auto& wait=!batch.timelineWaits.empty()?batch.timelineWaits.front():
                         batch.binaryWaits.empty()?batch.wait:batch.binaryWaits.front();
        Operations waits=dependencies.empty()?Operations{&wait,waitCount}:batch.graph->waits(wait);
        info.waitSemaphoreInfoCount=uint32_t(waits.size());
        info.pWaitSemaphoreInfos=waits.data();
        if(signalCount)signals[1]=!batch.timelineSignals.empty()?batch.timelineSignals.front():
                                  batch.binarySignals.empty()?batch.signal:batch.binarySignals.front();
        info.signalSemaphoreInfoCount=1+uint32_t(signalCount);
    }else{
        // One contiguous list per direction for one vkQueueSubmit2. This
        // copy never changes Graph's canonical dependency and return slots.
        info.waitSemaphoreInfoCount=uint32_t(waitCount+dependencies.size());
        info.signalSemaphoreInfoCount=uint32_t(1+signalCount+releases.size());
        const size_t total=size_t(info.signalSemaphoreInfoCount)+info.waitSemaphoreInfoCount;
        if(total>std::size(local)){
            // Very wide submissions reuse per-calling-thread storage. Grow
            // before taking the queue lock and never expose it to the graph.
            static thread_local std::vector<VkSemaphoreSubmitInfo> scratch;
            if(total>scratch.size()){
                try{scratch.resize(total);}
                catch(...){return VK_ERROR_OUT_OF_HOST_MEMORY;}
            }
            signals=scratch.data();
        }
        auto* next=signals+1;
        if(oneSignal)*next++=batch.signal;
        next=std::ranges::copy(batch.binarySignals,next).out;
        next=std::ranges::copy(batch.timelineSignals,next).out;
        next=std::ranges::copy(releases,next).out;
        info.pWaitSemaphoreInfos=next;
        if(oneWait)*next++=batch.wait;
        next=std::ranges::copy(batch.binaryWaits,next).out;
        next=std::ranges::copy(batch.timelineWaits,next).out;
        std::ranges::copy(dependencies,next);
    }
    signals[0]={VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signals[0].semaphore=timeline;signals[0].stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    info.pSignalSemaphoreInfos=signals;
    const auto start=recordStart();
    uint64_t locked{};
    VkResult result{};
    {
        // Issue only under the same mutex as vkQueueSubmit2. Recording can
        // complete in a different order to submission, including on failure.
        std::lock_guard lock(secondary?peer->mutex:queueMutex);
        locked=recordStart();
        // Recovery transfers a producer to the device owner. Do not admit
        // more work, but still permit a wait-only abandoned WSI acquisition.
        if(batch.command||signalCount){
            const auto fault=failedSubmissions.status();
            if(fault!=VK_SUCCESS)return fault;
            const auto stopped=waitFailure.load(std::memory_order_acquire);
            if(stopped!=VK_SUCCESS)return stopped;
        }
        const auto last=serial.load(std::memory_order_relaxed);
        if(last==UINT64_MAX)return VK_ERROR_TOO_MANY_OBJECTS;
        signals[0].value=last+1;
        if(transfers&&!batch.graph->canReturn())return VK_ERROR_INITIALIZATION_FAILED;
        if(transfers&&!multiple){
            auto values=batch.graph->signals({signals,info.signalSemaphoreInfoCount});
            info.pSignalSemaphoreInfos=values.data();
            info.signalSemaphoreInfoCount=uint32_t(values.size());
        }
        result=vkQueueSubmit2(selected.handle,1,&info,diagnostic);
        if(result==VK_SUCCESS){
            serial.store(last+1,std::memory_order_release);
            out={timeline,last+1};
            if(batch.graph)batch.graph->issued(out);
        }
    }
    if(traceSubmissions)std::printf("gpu_submit queue=%p family=%u source=%s slot=%u version=%llu point=%llu "
        "record_ns=%llu submit_ns=%llu locked_ns=%llu return_ns=%llu waits=%u signals=%u result=%d graph=%llu\n",
        static_cast<void*>(selected.handle),selected.family,batch.source,batch.slot,batch.version,signals[0].value,
        batch.recordStart,start,locked,nowNs(),info.waitSemaphoreInfoCount,info.signalSemaphoreInfoCount,int(result),
        batch.graph?batch.graph->generation():0);
    if(traceSubmissions&&transfers)for(const auto& s:batch.graph->returns())
        std::printf("gpu_return queue=%p point=%llu timeline=%p value=%llu stage=%llu result=%d\n",
            static_cast<void*>(selected.handle),signals[0].value,static_cast<void*>(s.semaphore),s.value,s.stageMask,int(result));
    if((peer||transfers)&&traceSubmissions)for(uint32_t i=0;i<info.waitSemaphoreInfoCount;++i){
        const auto& w=info.pWaitSemaphoreInfos[i];
        std::printf("gpu_dependency queue=%p point=%llu timeline=%p value=%llu stage=%llu\n",
                    static_cast<void*>(selected.handle),signals[0].value,static_cast<void*>(w.semaphore),w.value,w.stageMask);
    }
    return result;
}
VkResult Device::wait(gpu::TimelinePoint point,uint64_t timeoutNs)const noexcept{
    if(!issued(point))return VK_ERROR_INITIALIZATION_FAILED;
    const bool secondary=point.timeline!=completion;
    auto& completed=secondary?peer->completed:completedValue;
    auto known=completed.load(std::memory_order_acquire);
    if(known>=point.value)return VK_SUCCESS;
    const auto start=recordStart();
    const auto result=point.wait(dev,timeoutNs);
    if(result==VK_SUCCESS){
        // Share a successful host wait with all pools in this submission.
        // Never advance on a counter query or a timeout.
        while(known<point.value&&!completed.compare_exchange_weak(
            known,point.value,std::memory_order_release,std::memory_order_relaxed)){}
    }
    if(result!=VK_SUCCESS&&(result!=VK_TIMEOUT||timeoutNs==UINT64_MAX))
        rememberFailure(result);
    if(traceSubmissions)std::printf("gpu_wait queue=%p point=%llu timeout_ns=%llu begin_ns=%llu end_ns=%llu result=%d\n",
        static_cast<void*>(secondary?peer->handle:queue),point.value,timeoutNs,start,nowNs(),int(result));
    return result;
}
VkResult Device::finish(gpu::TimelinePoint point)const noexcept{
    if(const auto final=failedSubmissions.retiring(dev);gpu::terminal(final))return final;
    const bool failed=waitFailure.load(std::memory_order_acquire)!=VK_SUCCESS||
                      failedSubmissions.status()!=VK_SUCCESS;
    auto status=wait(point,failed?0:UINT64_MAX);
    if(gpu::terminal(status))return status;
    // No global drain or unbounded retry on a failed owner.
    return wait(point,1'000'000);
}
void Device::traceTicks(gpu::TimelinePoint point,uint64_t first,uint64_t last)const noexcept{
    const bool secondary=peer&&point.timeline==peer->completion;
    if(traceSubmissions)std::printf("gpu_ticks queue=%p point=%llu first=%llu last=%llu bits=%u period_ns=%.9g\n",
        static_cast<void*>(secondary?peer->handle:queue),point.value,first,last,
        secondary?peer->timestampBits:timestampBits,props.limits.timestampPeriod);
}
VkResult Device::drain(std::source_location site)const noexcept{
    if(!dev)return VK_SUCCESS;
    const auto start=recordStart();
    VkResult result;
    uint64_t locked{};
    auto idleDevice=[&]{
        if(start)locked=recordStart();
        result=vkDeviceWaitIdle(dev);
    };
    if(peer){
        std::scoped_lock lock(queueMutex,peer->mutex);
        idleDevice();
    }else{
        std::lock_guard lock(queueMutex);
        idleDevice();
    }
    if(result!=VK_SUCCESS)rememberFailure(result);
    if(traceSubmissions)std::printf("gpu_global queue=%p begin_ns=%llu locked_ns=%llu end_ns=%llu result=%d site=%s:%u\n",
        static_cast<void*>(queue),start,locked,nowNs(),int(result),site.file_name(),site.line());
    return result;
}
Device::~Device(){
    const auto result=close();
    if(result!=VK_SUCCESS){
        if(dev)std::fprintf(stderr,"GPU completion unconfirmed (%d), retaining device and pending storage\n",int(result));
        else std::fprintf(stderr,"GPU wait failed (%d), released only at device teardown\n",int(result));
    }
}
void Device::rememberFailure(VkResult result)const noexcept{
    auto first=VK_SUCCESS;
    waitFailure.compare_exchange_strong(first,result,std::memory_order_release,std::memory_order_relaxed);
}
void Device::destroy(){STUDIO_VK(close());}
VkResult Device::close()noexcept{
    if(outcome.released)return VK_SUCCESS;
    if(outcome.producer==VK_SUCCESS)outcome.producer=failedSubmissions.status();
    const auto prior=waitFailure.load(std::memory_order_acquire);
    const bool reported=prior!=VK_SUCCESS&&(outcome.attempts||outcome.producer==prior);
    // Called after producers stop. An unknown result cannot authorize
    // destruction. Retry once here, keeping the whole owner intact on error.
    for(unsigned attempt=0;;++attempt){
        const auto done=drain(); // releases the queue lock before any callback
        ++outcome.attempts;
        outcome.finalWait=done;
        outcome.firstWaitFailure=waitFailure.load(std::memory_order_acquire);
        const bool known=done==VK_SUCCESS||done==VK_ERROR_DEVICE_LOST;
        VkResult external=VK_SUCCESS;
        const bool retired=known&&failedSubmissions.retire(dev,done,&external);
        if(external!=VK_SUCCESS){
            rememberFailure(external);
            outcome.firstWaitFailure=waitFailure.load(std::memory_order_acquire);
            if(external==VK_ERROR_DEVICE_LOST)outcome.finalWait=external;
        }
        if(retired){
            if(outcome.finalWait==VK_ERROR_DEVICE_LOST)std::fprintf(stderr,"GPU device lost during final teardown\n");
            break;
        }
        if(attempt){
            outcome.result=external!=VK_SUCCESS?external:(known?VK_ERROR_INITIALIZATION_FAILED:done);
            return outcome.result;
        }
    }
    if(temporary)vkDestroyCommandPool(dev,temporary,nullptr);
    if(peer&&peer->completion)vkDestroySemaphore(dev,peer->completion,nullptr);
    if(completion)vkDestroySemaphore(dev,completion,nullptr);
    completion={};
    mappedPool.reset();
    if(allocator)vmaDestroyAllocator(allocator);
    if(dev)vkDestroyDevice(dev,nullptr);
    debugLabels={};
    calibratedClock=CalibratedClock::None;
    if(messenger)reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance,"vkDestroyDebugUtilsMessengerEXT"))(instance,messenger,nullptr);
    if(instance)vkDestroyInstance(instance,nullptr);
    raySupport.reset();meshSupport.reset();peer.reset();
    temporary={};allocator={};dev={};presentationEnabled=false;messenger={};instance={};
    outcome.released=true;
    const auto failure=waitFailure.exchange(VK_SUCCESS,std::memory_order_acq_rel);
    // Preserve the first fault for diagnostics. Never turn device loss into
    // success. A prior rejected teardown or retained producer already reported
    // its own failure before a subsequent successful final wait.
    outcome.firstWaitFailure=failure;
    const bool lost=outcome.finalWait==VK_ERROR_DEVICE_LOST||failure==VK_ERROR_DEVICE_LOST;
    outcome.result=lost?VK_ERROR_DEVICE_LOST:reported?VK_SUCCESS:failure;
    return outcome.result;
}
Buffer Device::buffer(VkDeviceSize bytes,VkBufferUsageFlags usageFlags,bool host,bool read,BufferSharing sharing) {
    return allocateBuffer(bytes,usageFlags,host,read,sharing,0);
}
Buffer Device::staging(VkDeviceSize bytes){
    // Large one-shot sources must not grow the mapped block that will
    // subsequently back smaller, persistent frame data.
    constexpr VkDeviceSize pooledLimit=32u<<20;
    return allocateBuffer(bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,true,false,BufferSharing::Exclusive,
                          bytes>pooledLimit?VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT:0);
}
Buffer Device::allocateBuffer(VkDeviceSize bytes,VkBufferUsageFlags usageFlags,bool host,bool read,
                              BufferSharing sharing,VmaAllocationCreateFlags flags){
    Buffer b;b.bytes=bytes;b.allocator=allocator;b.usage=usageFlags;
    auto ci=studio::gpu::allocation::bufferInfo(bytes,usageFlags);
    const uint32_t families[]{family,peer?peer->family:family};
    if(sharing==BufferSharing::GraphicsCompute&&families[0]!=families[1]){
        ci.sharingMode=VK_SHARING_MODE_CONCURRENT;
        ci.queueFamilyIndexCount=2;ci.pQueueFamilyIndices=families;
        b.concurrent=true;
    }
    studio::gpu::allocation::bytes(*this,ci);
    VmaAllocationCreateInfo info{};info.usage=host?VMA_MEMORY_USAGE_AUTO:VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if(host){
        info.flags=VMA_ALLOCATION_CREATE_MAPPED_BIT|(read?VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT:VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
        if(read)info.preferredFlags=VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    }
    info.flags|=flags;
    VmaAllocationInfo result{};
    // VkAabbPositionsKHR needs an 8-byte device address. On a heap of
    // mixed buffer sizes the driver's generic requirement may only be 4.
    if(usageFlags&VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR)
        STUDIO_VK(vmaCreateBufferWithAlignment(allocator,&ci,&info,8,&b.handle,&b.allocation,&result));
    else STUDIO_VK(vmaCreateBuffer(allocator,&ci,&info,&b.handle,&b.allocation,&result));
    b.identity=Buffer::freshIdentity();
    b.mapped=result.pMappedData;return b;
}
static bool canCreateView(VkImageUsageFlags usage){
    return (usage&(VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|
                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT))!=0;
}
static VkImageView makeView(const Image& im,VkImageViewType type,uint32_t first,uint32_t count){
    VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    ci.viewType=type;
    ci.image=im.handle;ci.format=im.format;ci.subresourceRange={im.aspect,0,im.mips,first,count};
    VkImageView view{};
    STUDIO_VK(vkCreateImageView(im.device,&ci,nullptr,&view));
    return view;
}
void Image::prepareSlices(){
    ensure(!shape.depth,"Volume images have no 2D layer attachments");
    ensure(handle&&view&&mips==1,"Projection slices require a live single-mip image");
    if(layers==1)return;
    slices.reserve(layers);
    for(uint32_t i=uint32_t(slices.size());i<layers;++i)
        slices.push_back(makeView(*this,VK_IMAGE_VIEW_TYPE_2D,i,1));
}
VkImageView Image::slice(uint32_t layer)const{
    ensure(view&&layer<layers&&(layers==1||slices.size()==layers),"Missing projection slice");
    return layers==1?view:slices[layer];
}
Image gpu::allocation::ImageRequest::create(bool forceArray)const{
    Image im;im.device=device.dev;im.allocator=device.allocator;im.extent=size;im.format=format;im.layers=layers;im.mips=mips;
    if(format==VK_FORMAT_D32_SFLOAT)im.aspect=VK_IMAGE_ASPECT_DEPTH_BIT;
    const auto ci=info();
    ensure(!forceArray||!shape.depth,"Volume images have no array view");
    im.shape=shape;
    const auto type=forceArray?VK_IMAGE_VIEW_TYPE_2D_ARRAY:shape.baseType(layers);
    im.samples=samples;im.usage=flags;
    VmaAllocationCreateInfo alloc{};alloc.usage=VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    STUDIO_VK(vmaCreateImage(device.allocator,&ci,&alloc,&im.handle,&im.allocation,nullptr));
    if(canCreateView(flags))im.view=makeView(im,type,0,layers);
    return im;
}
Image Device::image(VkExtent2D size,VkFormat format,VkImageUsageFlags flags,uint32_t layers,uint32_t mips,VkSampleCountFlagBits samples){
    return studio::gpu::allocation::ImageRequest(*this,size,format,flags,layers,mips,samples).create();
}
Image Device::arrayImage(VkExtent2D size,VkFormat format,VkImageUsageFlags flags,uint32_t layers,uint32_t mips,VkSampleCountFlagBits samples){
    return studio::gpu::allocation::ImageRequest(*this,size,format,flags,layers,mips,samples).create(true);
}
Image Device::external(VkImage image,VkExtent2D size,VkFormat format,uint32_t layers,VkImageUsageFlags usage){
    Image im;im.device=dev;im.handle=image;im.extent=size;im.format=format;im.layers=layers;
    im.usage=usage;
    if(format==VK_FORMAT_D32_SFLOAT)im.aspect=VK_IMAGE_ASPECT_DEPTH_BIT;
    if(canCreateView(usage))im.view=makeView(im,layers==1?VK_IMAGE_VIEW_TYPE_2D:VK_IMAGE_VIEW_TYPE_2D_ARRAY,0,layers);
    return im;
}
VkResult Device::recordImmediate(const std::function<void(VkCommandBuffer)>& record,uint64_t timeout){
    const auto start=recordStart();
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool=temporary;ai.commandBufferCount=1;
    VkCommandBuffer cmd{};
    STUDIO_VK(vkAllocateCommandBuffers(dev,&ai,&cmd));
    gpu::TimelinePoint done{};
    try{
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));record(cmd);STUDIO_VK(vkEndCommandBuffer(cmd));
        STUDIO_VK(submit({.source="immediate",.command=cmd,.recordStart=start},done));
    }catch(...){
        vkFreeCommandBuffers(dev,temporary,1,&cmd);
        throw;
    }
    // Retain the command buffer in its pool when a mandatory wait fails.
    const auto result=wait(done,timeout);
    if(gpu::terminal(result)){
        vkFreeCommandBuffers(dev,temporary,1,&cmd);
    }else if(timeout==UINT64_MAX&&gpu::terminal(finish(done))){
        vkFreeCommandBuffers(dev,temporary,1,&cmd);
        checkResult(result,"GPU immediate wait failed before final confirmation");
    }
    return result;
}
} // namespace studio
