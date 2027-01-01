// Test-only deterministic runtime. Not a headset driver. It is never linked into the application.
// Exposes the OpenXR loader negotiation ABI, owns real Vulkan array images, verifies submissions.
#define XR_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <limits>
#include <fstream>
#include <locale>
#include <type_traits>
#include <vector>

namespace test {
constexpr std::uint32_t width=160;
constexpr std::uint32_t height=96;
constexpr std::int64_t period=11111111;
constexpr std::int64_t start=3000000000;
constexpr std::uint32_t count=3;
enum class Phase { Idle,Waited,Begun,Acquired,ImageReady,Released };

struct State {
    XrInstance instance{};
    XrSession session{};
    XrSwapchain swap{};
    XrSpace local{};
    std::array<XrSpace,2> controller{};
    XrAction pose{},grab{};
    std::array<XrAction,2> haptic{};
    std::array<bool,2> pulsing{},signalActive{};
    std::array<float,2> signal{};
    std::array<XrTime,2> change{};
    bool handsRun{},noHaptics{},profileKnown{},changedProfile{},lostReported{};
    bool application{},asyncPlayback{},variable{};
    XrTime prediction=start;
    unsigned extraHidden{};
    std::ofstream trace,released;
    unsigned profilesBound{},poseMask{},floatMask{},locateMask{},pulseMask{},stopMask{};
    XrActionSet actions{};
    XrSessionState state{XR_SESSION_STATE_UNKNOWN};
    VkInstance vk{};
    VkPhysicalDevice gpu{};
    VkDevice device{};
    VkQueue queue{};
    std::uint32_t family{};
    std::array<VkImage,count> images{};
    std::array<VkDeviceMemory,count> alloc{};
    std::array<XrView,2> views{};
    std::uint32_t frame{},index{};
    bool restarted{},recenter{},running{},required{},steady{},unorm{},synchronized{},validation{};
    Phase phase{Phase::Idle};
} g;

template<class T>T handle(unsigned index) {
    static std::array<int,16> tags{};
    return reinterpret_cast<T>(&tags.at(index));
}

#define REQUIRE(expr) do { if(!(expr)) { std::fprintf(stderr,"[test XR] %s:%d: %s\n",__func__,__LINE__,#expr); return XR_ERROR_VALIDATION_FAILURE; } } while(false)

XrResult XRAPI_CALL xrEnumerateInstanceExtensionProperties(const char*,std::uint32_t capacity,
    std::uint32_t* n,XrExtensionProperties* out) {
    *n=1;
    if(capacity) {
        out[0].extensionVersion=XR_KHR_vulkan_enable2_SPEC_VERSION;
        std::snprintf(out[0].extensionName,sizeof(out[0].extensionName),"%s",XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME);
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrCreateInstance(const XrInstanceCreateInfo* info,XrInstance* inst) {
    REQUIRE(info->enabledExtensionCount==1 && !std::strcmp(info->enabledExtensionNames[0],XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME));
    g={};
    g.application=std::getenv("STUDIO_TEST_XR_APP_HANDS")!=nullptr;
    g.asyncPlayback=g.application && std::getenv("STUDIO_TEST_XR_ASYNC");
    g.variable=g.asyncPlayback && std::getenv("STUDIO_TEST_XR_VARIABLE");
    if(g.variable && std::getenv("STUDIO_TEST_XR_SUSPEND")) g.extraHidden=360;
    g.handsRun=g.application || std::getenv("STUDIO_TEST_XR_HANDS")!=nullptr;
    if(const auto* file=std::getenv("STUDIO_TEST_XR_APP_TRACE"); g.application && file) {
        g.trace.open(file,std::ios::binary|std::ios::noreplace);
        if(!g.trace) {
            std::fprintf(stderr,"[test XR] cannot create a new application trace at %s\n",file);
            return XR_ERROR_INITIALIZATION_FAILED;
        }
        g.trace.imbue(std::locale::classic());
        g.trace.precision(9);
        g.trace<<std::boolalpha;
    }
    // The simultaneous window test compares both runtime-owned layers
    // against independent offscreen producers, including after resize.
    if(const auto* file=std::getenv("STUDIO_TEST_XR_RELEASED"); g.application && file) {
        g.released.open(file,std::ios::binary|std::ios::noreplace);
        if(!g.released) return XR_ERROR_INITIALIZATION_FAILED;
    }
    g.noHaptics=std::getenv("STUDIO_TEST_XR_NO_HAPTICS")!=nullptr;
    g.steady=g.handsRun || std::getenv("STUDIO_TEST_XR_STEADY")!=nullptr;
    g.validation=std::getenv("STUDIO_TEST_XR_CHECK_PIXELS")!=nullptr;
    g.unorm=std::getenv("STUDIO_TEST_XR_UNORM")!=nullptr;
    *inst=g.instance=handle<XrInstance>(0);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrDestroyInstance(XrInstance inst) {
    REQUIRE(inst==g.instance && !g.session && !g.actions);
    if(g.trace.is_open()) g.trace.close();
    if(g.released.is_open()) g.released.close();
    g.instance=nullptr;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrResultToString(XrInstance,XrResult r,char out[XR_MAX_RESULT_STRING_SIZE]) {
    std::snprintf(out,XR_MAX_RESULT_STRING_SIZE,"TestRuntime(%d)",int(r));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrGetInstanceProperties(XrInstance,XrInstanceProperties* out) {
    std::snprintf(out->runtimeName,sizeof(out->runtimeName),"Studio test runtime (simulated poses)");
    out->runtimeVersion=XR_MAKE_VERSION(1,0,0);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrGetSystem(XrInstance,const XrSystemGetInfo* info,XrSystemId* system) {
    REQUIRE(info->formFactor==XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY);
    *system=101;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrGetVulkanGraphicsRequirements2KHR(XrInstance,XrSystemId s,XrGraphicsRequirementsVulkanKHR* req) {
    REQUIRE(s==101 && req->type==XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR);
    req->minApiVersionSupported=std::getenv("STUDIO_TEST_XR_COMPAT13")?XR_MAKE_VERSION(1,3,0):XR_MAKE_VERSION(1,4,0);
    req->maxApiVersionSupported=XR_MAKE_VERSION(1,4,0);
    g.required=true;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrEnumerateViewConfigurationViews(XrInstance,XrSystemId,XrViewConfigurationType type,
    std::uint32_t capacity,std::uint32_t* n,XrViewConfigurationView* out) {
    REQUIRE(type==XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO);
    *n=2;
    if(capacity) {
        REQUIRE(capacity==2);
        for(unsigned i=0;i<2;i++) {
            out[i].recommendedImageRectWidth=width-i*16;
            out[i].recommendedImageRectHeight=height;
            out[i].maxImageRectWidth=width;
            out[i].maxImageRectHeight=height;
            out[i].recommendedSwapchainSampleCount=1;
            out[i].maxSwapchainSampleCount=1;
        }
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrEnumerateEnvironmentBlendModes(XrInstance,XrSystemId,XrViewConfigurationType,
    std::uint32_t capacity,std::uint32_t* n,XrEnvironmentBlendMode* out) {
    *n=1;
    if(capacity) *out=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrCreateVulkanInstanceKHR(XrInstance,const XrVulkanInstanceCreateInfoKHR* ci,VkInstance* inst,VkResult* result) {
    REQUIRE(ci->systemId==101 && g.required && ci->type==XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR && ci->pfnGetInstanceProcAddr);
    REQUIRE(ci->vulkanCreateInfo && ci->vulkanCreateInfo->pApplicationInfo);
    REQUIRE(ci->vulkanCreateInfo->pApplicationInfo->apiVersion==
            (std::getenv("STUDIO_TEST_XR_COMPAT13")?VK_API_VERSION_1_3:VK_API_VERSION_1_4));
    const auto create=reinterpret_cast<PFN_vkCreateInstance>(ci->pfnGetInstanceProcAddr(nullptr,"vkCreateInstance"));
    REQUIRE(create);
    *result=create(ci->vulkanCreateInfo,ci->vulkanAllocator,inst);
    if(*result==VK_SUCCESS) g.vk=*inst;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrGetVulkanGraphicsDevice2KHR(XrInstance,const XrVulkanGraphicsDeviceGetInfoKHR* info,VkPhysicalDevice* dev) {
    REQUIRE(g.vk && info->vulkanInstance==g.vk && info->systemId==101);
    std::uint32_t n{};
    REQUIRE(vkEnumeratePhysicalDevices(g.vk,&n,nullptr)==VK_SUCCESS && n);
    std::vector<VkPhysicalDevice> devices(n);
    REQUIRE(vkEnumeratePhysicalDevices(g.vk,&n,devices.data())==VK_SUCCESS);
    g.gpu=devices.front();
    for(auto gpu:devices) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu,&props);
        if(props.deviceType==VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU){g.gpu=gpu;break;}
    }
    *dev=g.gpu;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrCreateVulkanDeviceKHR(XrInstance,const XrVulkanDeviceCreateInfoKHR* ci,VkDevice* dev,VkResult* result) {
    REQUIRE(ci->systemId==101 && ci->vulkanPhysicalDevice==g.gpu && ci->pfnGetInstanceProcAddr);
    const auto create=reinterpret_cast<PFN_vkCreateDevice>(ci->pfnGetInstanceProcAddr(g.vk,"vkCreateDevice"));
    REQUIRE(create);
    *result=create(ci->vulkanPhysicalDevice,ci->vulkanCreateInfo,ci->vulkanAllocator,dev);
    if(*result==VK_SUCCESS) g.device=*dev;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrCreateSession(XrInstance,const XrSessionCreateInfo* info,XrSession* session) {
    const auto& binding=*static_cast<const XrGraphicsBindingVulkan2KHR*>(info->next);
    REQUIRE(info->systemId==101 && g.device && binding.device==g.device && binding.physicalDevice==g.gpu &&
            binding.instance==g.vk && binding.type==XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR);
    g.family=binding.queueFamilyIndex;
    vkGetDeviceQueue(binding.device,g.family,binding.queueIndex,&g.queue);
    *session=g.session=handle<XrSession>(0);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrDestroySession(XrSession s) {
    REQUIRE(s==g.session && !g.swap && !g.controller[0] && !g.controller[1] && !g.local && g.phase==Phase::Idle);
    g.session=nullptr;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrCreateReferenceSpace(XrSession,const XrReferenceSpaceCreateInfo* info,XrSpace* space) {
    REQUIRE(info->referenceSpaceType==XR_REFERENCE_SPACE_TYPE_LOCAL && info->poseInReferenceSpace.orientation.w==1);
    *space=g.local=handle<XrSpace>(0);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrDestroySpace(XrSpace s) {
    if(s==g.local) g.local=nullptr;
    for(auto& hand:g.controller) if(s==hand) hand=nullptr;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrStringToPath(XrInstance,const char* text,XrPath* out) {
    std::string_view path(text);
    if(path=="/interaction_profiles/khr/simple_controller") *out=3;
    else if(path=="/interaction_profiles/oculus/touch_controller") *out=4;
    else {
        *out=100;
        constexpr std::string_view prefix[]{"/user/hand/left","/user/hand/right"};
        for(unsigned i=0;i<2;++i) if(path.starts_with(prefix[i])) {
            auto suffix=path.substr(prefix[i].size());
            if(suffix.empty()) *out=1+i;
            else if(suffix=="/input/grip/pose") *out=10+i;
            else if(suffix=="/input/select/click") *out=20+i;
            else if(suffix=="/output/haptic") *out=30+i;
            else if(suffix=="/input/squeeze/value") *out=40+i;
        }
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrCreateActionSet(XrInstance,const XrActionSetCreateInfo*,XrActionSet* set) {
    *set=g.actions=handle<XrActionSet>(0);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrCreateAction(XrActionSet set,const XrActionCreateInfo* info,XrAction* action) {
    REQUIRE(set==g.actions);
    if(info->actionType==XR_ACTION_TYPE_VIBRATION_OUTPUT) {
        REQUIRE(info->countSubactionPaths==1 && (info->subactionPaths[0]==1 || info->subactionPaths[0]==2));
        const unsigned i=unsigned(info->subactionPaths[0]-1);
        *action=g.haptic[i]=handle<XrAction>(2+i);
        return XR_SUCCESS;
    }
    REQUIRE(info->countSubactionPaths==2 && info->subactionPaths[0]==1 && info->subactionPaths[1]==2);
    if(info->actionType==XR_ACTION_TYPE_POSE_INPUT) *action=g.pose=handle<XrAction>(0);
    else if(info->actionType==XR_ACTION_TYPE_FLOAT_INPUT) *action=g.grab=handle<XrAction>(1);
    else return XR_ERROR_ACTION_TYPE_MISMATCH;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrSuggestInteractionProfileBindings(XrInstance,const XrInteractionProfileSuggestedBinding* info) {
    if(info->interactionProfile!=3 && info->interactionProfile!=4) return XR_ERROR_PATH_UNSUPPORTED;
    if(g.noHaptics && info->countSuggestedBindings==6) return XR_ERROR_PATH_UNSUPPORTED;
    REQUIRE(info->countSuggestedBindings==(g.noHaptics?4u:6u));
    const auto* bindings=info->suggestedBindings;
    for(unsigned i=0;i<2;++i) {
        REQUIRE(bindings[i*2].action==g.pose && bindings[i*2].binding==10+i);
        const auto button=info->interactionProfile==3?20u:40u;
        REQUIRE(bindings[i*2+1].action==g.grab && bindings[i*2+1].binding==button+i);
        if(!g.noHaptics)
            REQUIRE(bindings[4+i].action==g.haptic[i] && bindings[4+i].binding==30+i);
    }
    ++g.profilesBound;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrAttachSessionActionSets(XrSession,const XrSessionActionSetsAttachInfo* info) {
    REQUIRE(info->countActionSets==1 && info->actionSets[0]==g.actions && g.profilesBound==2);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrGetCurrentInteractionProfile(XrSession s,XrPath user,XrInteractionProfileState* out) {
    REQUIRE(s==g.session && (user==1 || user==2));
    out->interactionProfile=(g.handsRun && g.frame>=15 && user==1)?4:3;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrCreateActionSpace(XrSession,const XrActionSpaceCreateInfo* info,XrSpace* out) {
    REQUIRE(info->action==g.pose && info->poseInActionSpace.orientation.w==1);
    REQUIRE(info->subactionPath==1 || info->subactionPath==2);
    const unsigned i=unsigned(info->subactionPath-1);
    *out=g.controller[i]=handle<XrSpace>(1+i);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrDestroyActionSet(XrActionSet set) {
    REQUIRE(set==g.actions);
    g.actions=nullptr;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrEnumerateSwapchainFormats(XrSession,std::uint32_t capacity,std::uint32_t* n,std::int64_t* out) {
    *n=g.unorm?1:2;
    if(capacity) {
        out[0]=VK_FORMAT_R8G8B8A8_UNORM;
        if(!g.unorm) out[1]=VK_FORMAT_R8G8B8A8_SRGB;
    }
    return XR_SUCCESS;
}
std::uint32_t memoryType(std::uint32_t mask,VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(g.gpu,&props);
    for(unsigned i=0;i<props.memoryTypeCount;i++) {
        if((mask&(1u<<i)) && (props.memoryTypes[i].propertyFlags&flags)==flags) return i;
    }
    return UINT32_MAX;
}
XrResult XRAPI_CALL xrCreateSwapchain(XrSession,const XrSwapchainCreateInfo* info,XrSwapchain* swap) {
    REQUIRE(info->arraySize==2 && info->faceCount==1 && info->mipCount==1 && info->sampleCount==1 &&
            info->width==width && info->height==height && info->usageFlags==XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT);
    REQUIRE(info->format==(g.unorm?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8G8B8A8_SRGB));
    for(unsigned i=0;i<count;i++) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType=VK_IMAGE_TYPE_2D;
        ci.format=VkFormat(info->format);
        ci.extent={width,height,1};ci.mipLevels=1;ci.arrayLayers=2;
        ci.samples=VK_SAMPLE_COUNT_1_BIT; ci.tiling=VK_IMAGE_TILING_OPTIMAL;
        ci.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        REQUIRE(vkCreateImage(g.device,&ci,nullptr,&g.images[i])==VK_SUCCESS);
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(g.device,g.images[i],&req);
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.memoryTypeIndex=memoryType(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        alloc.allocationSize=req.size;
        REQUIRE(vkAllocateMemory(g.device,&alloc,nullptr,&g.alloc[i])==VK_SUCCESS);
        REQUIRE(vkBindImageMemory(g.device,g.images[i],g.alloc[i],0)==VK_SUCCESS);
    }
    *swap=g.swap=handle<XrSwapchain>(0);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrEnumerateSwapchainImages(XrSwapchain swap,std::uint32_t capacity,std::uint32_t* n,
                                              XrSwapchainImageBaseHeader* output) {
    REQUIRE(swap==g.swap);
    *n=count;
    if(capacity) {
        REQUIRE(capacity>=count);
        auto* images=reinterpret_cast<XrSwapchainImageVulkan2KHR*>(output);
        for(unsigned i=0;i<count;i++) {
            REQUIRE(images[i].type==XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR);
            images[i].image=g.images[i];
        }
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrDestroySwapchain(XrSwapchain swap) {
    REQUIRE(swap==g.swap && g.phase==Phase::Idle);
    for(unsigned i=0;i<count;i++) {
        vkDestroyImage(g.device,g.images[i],nullptr);
        vkFreeMemory(g.device,g.alloc[i],nullptr);
    }
    g.swap=nullptr;
    return XR_SUCCESS;
}

XrDuration displayPeriod(unsigned frame) {
    if(!g.variable || frame<=12 || frame>76+g.extraHidden) return period;
    if(frame<=32) return 8'333'333;
    return 13'888'889;
}
bool hidden() { return g.variable && g.frame>=37 && g.frame<=66+g.extraHidden; }
XrTime sampleTime() { return g.prediction; }

// Optional side channel for the actual application. This is the mock's view of the
// OpenXR API, independent of the engine's logical edge or interaction event trace.
void traceHeader(const char* event,unsigned i=2) {
    g.trace<<"{\"frame\":"<<g.frame<<",\"predictedDisplayNs\":"<<sampleTime()
           <<",\"type\":\""<<event<<"\"";
    if(i<2) g.trace<<",\"side\":\""<<(i?"right":"left")<<"\"";
}
void tracePose(unsigned i,const XrSpaceLocation* loc) {
    if(!g.trace.is_open()) return;
    traceHeader("pose",i);
    const auto flags=loc?loc->locationFlags:0;
    constexpr auto valid=XR_SPACE_LOCATION_POSITION_VALID_BIT|XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    constexpr auto tracked=XR_SPACE_LOCATION_POSITION_TRACKED_BIT|XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
    bool usable=false;
    if(loc && (flags&valid)==valid) {
        const auto& p=loc->pose.position;
        const auto& q=loc->pose.orientation;
        usable=std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
               std::abs(q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w-1.f)<.01f;
    }
    g.trace<<",\"active\":"<<(loc!=nullptr)<<",\"flags\":"<<flags<<",\"valid\":"<<usable
           <<",\"tracked\":"<<(usable && (flags&tracked)==tracked);
    if(loc) {
        const auto& p=loc->pose.position;
        const auto& q=loc->pose.orientation;
        g.trace<<",\"position\":["<<p.x<<','<<p.y<<','<<p.z<<"],\"orientationWxyz\":["
               <<q.w<<','<<q.x<<','<<q.y<<','<<q.z<<']';
    }
    g.trace<<"}\n";
}
void traceGrip(unsigned i,const XrActionStateFloat& signal) {
    if(!g.trace.is_open()) return;
    traceHeader("grip",i);
    g.trace<<",\"active\":"<<(signal.isActive!=XR_FALSE)<<",\"value\":";
    if(std::isfinite(signal.currentState)) g.trace<<signal.currentState;
    else g.trace<<"null";
    g.trace<<",\"changed\":"<<(signal.changedSinceLastSync!=XR_FALSE)
           <<",\"gripChangeNs\":"<<signal.lastChangeTime<<"}\n";
}
XrResult XRAPI_CALL xrPollEvent(XrInstance,XrEventDataBuffer* event) {
    if(g.state==XR_SESSION_STATE_FOCUSED && (!g.profileKnown || (g.handsRun && g.frame==15 && !g.changedProfile))) {
        XrEventDataInteractionProfileChanged profile{XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED};
        profile.session=g.session;
        std::memcpy(event,&profile,sizeof(profile));
        g.changedProfile=g.profileKnown;
        g.profileKnown=true;
        return XR_SUCCESS;
    }
    if(g.handsRun && g.frame==25 && !g.lostReported) {
        XrEventDataEventsLost loss{XR_TYPE_EVENT_DATA_EVENTS_LOST};
        loss.lostEventCount=2;
        std::memcpy(event,&loss,sizeof(loss));
        g.lostReported=true;
        return XR_SUCCESS;
    }
    XrSessionState next=XR_SESSION_STATE_UNKNOWN;
    if(g.state==XR_SESSION_STATE_UNKNOWN) next=XR_SESSION_STATE_IDLE;
    else if(g.state==XR_SESSION_STATE_IDLE) next=!g.variable && g.frame>=11?XR_SESSION_STATE_EXITING:XR_SESSION_STATE_READY;
    else if(g.state==XR_SESSION_STATE_READY && g.running) next=XR_SESSION_STATE_SYNCHRONIZED;
    // Lose input focus while the eyes still display, suspend both eyes,
    // resume without input, then stop and restart the same session.
    else if(g.variable && g.frame==80+g.extraHidden && !g.restarted && g.running) {
        if(g.state==XR_SESSION_STATE_FOCUSED) next=XR_SESSION_STATE_VISIBLE;
        else if(g.state==XR_SESSION_STATE_VISIBLE) next=XR_SESSION_STATE_SYNCHRONIZED;
        else if(g.state==XR_SESSION_STATE_SYNCHRONIZED) next=XR_SESSION_STATE_STOPPING;
    } else if(g.variable && g.frame>=24 && g.frame<72+g.extraHidden) {
        if(g.state==XR_SESSION_STATE_FOCUSED) next=XR_SESSION_STATE_VISIBLE;
        else if(g.state==XR_SESSION_STATE_VISIBLE && g.frame>=36 && g.frame<66+g.extraHidden) next=XR_SESSION_STATE_SYNCHRONIZED;
        else if(g.state==XR_SESSION_STATE_SYNCHRONIZED && g.frame>=66+g.extraHidden) next=XR_SESSION_STATE_VISIBLE;
    } else if(g.state==XR_SESSION_STATE_SYNCHRONIZED) next=XR_SESSION_STATE_VISIBLE;
    else if(g.state==XR_SESSION_STATE_VISIBLE) next=XR_SESSION_STATE_FOCUSED;
    else if((!g.steady || g.asyncPlayback) && g.state==XR_SESSION_STATE_FOCUSED) {
        if(g.frame==5 && !g.recenter) {
            XrEventDataReferenceSpaceChangePending info{XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING};
            info.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_LOCAL;
            info.session=g.session;
            info.changeTime=start+period*7;
            std::memcpy(event,&info,sizeof(info));
            g.recenter=true;
            return XR_SUCCESS;
        }
        if(!g.steady && ((g.frame==8 && !g.restarted) || g.frame==11)) next=XR_SESSION_STATE_STOPPING;
    } else if(g.state==XR_SESSION_STATE_STOPPING && !g.running) {
        g.restarted=true;
        next=XR_SESSION_STATE_IDLE;
    }
    if(next==XR_SESSION_STATE_UNKNOWN) return XR_EVENT_UNAVAILABLE;
    XrEventDataSessionStateChanged change{XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED};
    change.state=g.state=next;
    change.session=g.session;
    change.time=sampleTime();
    std::memcpy(event,&change,sizeof(change));
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrBeginSession(XrSession s,const XrSessionBeginInfo* info) {
    REQUIRE(s==g.session && !g.running && g.state==XR_SESSION_STATE_READY &&
            info->primaryViewConfigurationType==XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO);
    g.running=true;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrEndSession(XrSession s) {
    REQUIRE(s==g.session && g.running && g.state==XR_SESSION_STATE_STOPPING && g.phase==Phase::Idle);
    g.running=false;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrWaitFrame(XrSession,const XrFrameWaitInfo*,XrFrameState* out) {
    REQUIRE(g.running && g.phase==Phase::Idle);
    ++g.frame;
    // A compositor can skip a prediction without changing its new period.
    const auto cadence=displayPeriod(g.frame);
    const auto delta=cadence*((g.variable && (g.frame==18 || g.frame==85+g.extraHidden))?3:1);
    if(g.handsRun && !g.noHaptics) std::this_thread::sleep_for(std::chrono::nanoseconds(delta));
    g.phase=Phase::Waited;
    g.prediction+=delta;
    out->predictedDisplayPeriod=cadence;
    out->predictedDisplayTime=sampleTime();
    out->shouldRender=(g.steady || g.frame!=2) && !(g.asyncPlayback && g.frame==9) && !hidden();
    g.synchronized=false;
    g.floatMask=g.poseMask=g.locateMask=g.pulseMask=g.stopMask=0;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrBeginFrame(XrSession,const XrFrameBeginInfo*) {
    REQUIRE(g.phase==Phase::Waited);
    g.phase=Phase::Begun;
    return XR_SUCCESS;
}
float shift() { return .01f*float((g.frame-1)%50); }
XrResult XRAPI_CALL xrLocateViews(XrSession,const XrViewLocateInfo* info,XrViewState* state,
                                  std::uint32_t capacity,std::uint32_t* n,XrView* out) {
    REQUIRE(g.phase==Phase::Begun && capacity==2 && info->space==g.local && info->displayTime==sampleTime());
    state->viewStateFlags=XR_VIEW_STATE_POSITION_VALID_BIT|XR_VIEW_STATE_ORIENTATION_VALID_BIT|
                          XR_VIEW_STATE_POSITION_TRACKED_BIT|XR_VIEW_STATE_ORIENTATION_TRACKED_BIT;
    if((!g.steady && g.frame==3) || (g.asyncPlayback && g.frame==10))
        state->viewStateFlags=XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    if(g.asyncPlayback && g.frame==13) state->viewStateFlags&=~XR_VIEW_STATE_POSITION_TRACKED_BIT;
    if(!g.steady && g.frame==10) state->viewStateFlags&=~XR_VIEW_STATE_POSITION_TRACKED_BIT;
    *n=2;
    for(unsigned i=0;i<2;i++) {
        out[i].pose={{0,0,0,1},{.2f+shift()+(i?.032f:-.032f),1.60f,-.10f}};
        out[i].fov=i?XrFovf{-.72f,.87f,.68f,-.62f}:XrFovf{-.87f,.72f,.68f,-.62f};
        g.views[i]=out[i];
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrSyncActions(XrSession,const XrActionsSyncInfo* info) {
    REQUIRE(!g.synchronized && info->countActiveActionSets==1 && info->activeActionSets[0].actionSet==g.actions);
    REQUIRE(info->activeActionSets[0].subactionPath==XR_NULL_PATH);
    g.synchronized=true;
    if(g.trace.is_open()) {
        traceHeader("sync");
        g.trace<<",\"focused\":"<<(g.frame!=11)<<"}\n";
    }
    if(g.handsRun && g.frame==11) {
        g.signalActive={};
        g.pulsing={};
        return XR_SESSION_NOT_FOCUSED;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrGetActionStatePose(XrSession,const XrActionStateGetInfo* info,XrActionStatePose* out) {
    REQUIRE(g.synchronized && info->action==g.pose && (info->subactionPath==1 || info->subactionPath==2));
    const unsigned i=unsigned(info->subactionPath-1);
    REQUIRE(!(g.poseMask & (1u<<i)));
    g.poseMask|=1u<<i;
    out->isActive=!((!g.steady && g.frame==4 && i==1) || (g.handsRun && g.frame==19 && i==0));
    if(!out->isActive) tracePose(i,nullptr);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrGetActionStateFloat(XrSession,const XrActionStateGetInfo* info,XrActionStateFloat* out) {
    REQUIRE(g.synchronized && info->action==g.grab && (info->subactionPath==1 || info->subactionPath==2));
    const unsigned i=unsigned(info->subactionPath-1);
    REQUIRE(!(g.floatMask & (1u<<i)));
    g.floatMask|=1u<<i;
    constexpr float values[2][24]{
        {.90f,.20f,.72f,.9f,.9f,.05f,.9f,.40f,.30f,.8f,0,.1f,.9f,.85f,.75f,.8f,.2f,.99f,.99f,.2f,.75f,.75f,.1f,.8f},
        {.15f,.90f,.50f,.50f,.38f,.99f,.95f,.95f,.20f,.75f,0,.8f,.02f,.63f,.7f,.8f,.8f,.90f,.3f,.8f,.8f,.8f,.1f,.9f}
    };
    out->isActive=!(g.handsRun && g.frame==17 && i==1);
    if(!out->isActive) {
        g.signalActive[i]=false;
        out->currentState=0;
        out->changedSinceLastSync=XR_FALSE;
        out->lastChangeTime=0;
        traceGrip(i,*out);
        return XR_SUCCESS;
    }
    float value=.1f;
    if(g.handsRun) value=values[i][(g.frame-1)%24];
    else if(i==1) value=g.frame==5?.9f:g.frame==6?.5f:.1f;
    out->currentState=value;
    out->changedSinceLastSync=g.signalActive[i] && value!=g.signal[i];
    if(!g.signalActive[i] || out->changedSinceLastSync)
        g.change[i]=sampleTime()-21'000'000-1'000*i;
    out->lastChangeTime=g.change[i];
    g.signalActive[i]=true;
    g.signal[i]=value;
    if(g.handsRun && g.frame==22 && i==0) out->currentState=std::numeric_limits<float>::quiet_NaN();
    traceGrip(i,*out);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrLocateSpace(XrSpace s,XrSpace base,XrTime time,XrSpaceLocation* out) {
    REQUIRE((s==g.controller[0] || s==g.controller[1]) && base==g.local && time==sampleTime());
    const unsigned i=s==g.controller[0]?0:1;
    REQUIRE((g.poseMask & (1u<<i)) && !(g.locateMask & (1u<<i)));
    g.locateMask|=1u<<i;
    out->locationFlags=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT|
                       XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT|XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
    if((!g.steady && g.frame==8 && i==1) || (g.handsRun && g.frame==4 && i==0))
        out->locationFlags&=~XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
    if(g.handsRun && g.frame==7 && i==1) out->locationFlags&=~XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
    out->pose=i?XrPosef{{0,.70710678118f,0,.70710678118f},{.45f,1.1f,-.7f}}
               :XrPosef{{0,-.70710678118f,0,.70710678118f},{-.05f,1.2f,-.6f}};
    if(g.handsRun && g.frame==21 && i==1) out->pose.orientation={0,0,0,0};
    tracePose(i,out);
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrEnumerateBoundSourcesForAction(XrSession s,const XrBoundSourcesForActionEnumerateInfo* info,
                                                    std::uint32_t capacity,std::uint32_t* n,XrPath* outputs) {
    REQUIRE(s==g.session && (info->action==g.haptic[0] || info->action==g.haptic[1]));
    const unsigned i=info->action==g.haptic[0]?0:1;
    *n=(g.noHaptics || (g.handsRun && g.frame==7 && i==0))?0:1;
    if(g.trace.is_open()) {
        traceHeader("bound",i);
        g.trace<<",\"count\":"<<*n<<"}\n";
    }
    if(capacity && *n) outputs[0]=30+i;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrApplyHapticFeedback(XrSession s,const XrHapticActionInfo* info,const XrHapticBaseHeader* header) {
    REQUIRE(!g.noHaptics && s==g.session && header->type==XR_TYPE_HAPTIC_VIBRATION);
    REQUIRE(info->subactionPath==1 || info->subactionPath==2);
    const unsigned i=unsigned(info->subactionPath-1);
    REQUIRE(info->action==g.haptic[i]);
    const auto& pulse=*reinterpret_cast<const XrHapticVibration*>(header);
    REQUIRE(pulse.duration>=1'000'000 && pulse.duration<=80'000'000 && pulse.frequency>=0 && pulse.frequency<=320);
    REQUIRE(pulse.amplitude>0 && pulse.amplitude<=1);
    if(g.handsRun) {
        REQUIRE(!(g.pulseMask & (1u<<i)));
        if(g.trace.is_open()) {
            traceHeader("pulse",i);
            g.trace<<",\"amplitude\":"<<pulse.amplitude<<",\"durationNs\":"<<pulse.duration
                   <<",\"frequencyHz\":"<<pulse.frequency<<",\"submitted\":"<<(g.frame!=13)<<"}\n";
        }
        if(!g.application && g.frame==2) REQUIRE(i==1 && pulse.duration==20'000'000 && pulse.frequency==0 && pulse.amplitude==.25f);
        if(!g.application && g.frame==3) REQUIRE(i==0 && pulse.duration==20'000'000 && pulse.frequency==120 && pulse.amplitude==.35f);
        if(g.frame==13) return XR_SESSION_NOT_FOCUSED;
    }
    g.pulseMask|=1u<<i;
    g.pulsing[i]=true;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrStopHapticFeedback(XrSession s,const XrHapticActionInfo* info) {
    REQUIRE(s==g.session && (info->subactionPath==1 || info->subactionPath==2));
    const unsigned i=unsigned(info->subactionPath-1);
    REQUIRE(info->action==g.haptic[i]);
    if(g.trace.is_open()) {
        traceHeader("stop",i);
        g.trace<<",\"stopped\":"<<(g.frame!=11)<<"}\n";
    }
    if(g.handsRun && g.frame==11) return XR_SESSION_NOT_FOCUSED;
    if(!g.application && g.handsRun && g.frame==3 && i==1) REQUIRE(g.pulsing[0]);
    g.pulsing[i]=false;
    g.stopMask|=1u<<i;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrAcquireSwapchainImage(XrSwapchain swap,const XrSwapchainImageAcquireInfo*,std::uint32_t* index) {
    REQUIRE(g.phase==Phase::Begun && swap==g.swap);
    REQUIRE(g.steady || (g.frame!=2 && g.frame!=3));
    *index=g.index=(g.frame-1)%count;
    g.phase=Phase::Acquired;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrWaitSwapchainImage(XrSwapchain swap,const XrSwapchainImageWaitInfo* info) {
    REQUIRE(g.phase==Phase::Acquired && swap==g.swap && info->timeout>0);
    g.phase=Phase::ImageReady;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL xrReleaseSwapchainImage(XrSwapchain swap,const XrSwapchainImageReleaseInfo*) {
    REQUIRE(g.phase==Phase::ImageReady && swap==g.swap);
    g.phase=Phase::Released;
    return XR_SUCCESS;
}

// The runtime, not the application, reads back both layers after the release. This also exercises
// release/submission ordering and checks the real Vulkan layout through synchronization validation.
bool checkStereoPixels() {
    VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    const bool full=g.released.is_open();
    b.size=full?VkDeviceSize(width)*height*8:8;
    b.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer{};
    if(vkCreateBuffer(g.device,&b,nullptr,&buffer)!=VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(g.device,buffer,&req);
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    a.allocationSize=req.size;
    a.memoryTypeIndex=memoryType(req.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory allocation{};
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pc.queueFamilyIndex=g.family;
    VkCommandPool pool{};
    const auto verify=[&] {
        if(vkAllocateMemory(g.device,&a,nullptr,&allocation)!=VK_SUCCESS ||
           vkBindBufferMemory(g.device,buffer,allocation,0)!=VK_SUCCESS ||
           vkCreateCommandPool(g.device,&pc,nullptr,&pool)!=VK_SUCCESS) return false;
        VkCommandBufferAllocateInfo cmdInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cmdInfo.commandPool=pool;
        cmdInfo.commandBufferCount=1;
        VkCommandBuffer cmd{};
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if(vkAllocateCommandBuffers(g.device,&cmdInfo,&cmd)!=VK_SUCCESS || vkBeginCommandBuffer(cmd,&begin)!=VK_SUCCESS) return false;
        VkImageMemoryBarrier b1{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b1.image=g.images[g.index];
        b1.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,2};
        b1.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        b1.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        b1.oldLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b1.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b1.srcQueueFamilyIndex=b1.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,0,nullptr,0,nullptr,1,&b1);
        VkBufferImageCopy copy{};
        copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,2};
        copy.imageExtent=full?VkExtent3D{width,height,1}:VkExtent3D{1,1,1};
        if(!full) copy.imageOffset={int(width/2),int(height/2),0};
        vkCmdCopyImageToBuffer(cmd,b1.image,b1.newLayout,buffer,1,&copy);
        std::swap(b1.oldLayout,b1.newLayout);
        std::swap(b1.srcAccessMask,b1.dstAccessMask);
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_HOST_BIT,
                             0,1,&host,0,nullptr,1,&b1);
        if(vkEndCommandBuffer(cmd)!=VK_SUCCESS) return false;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;
        submit.pCommandBuffers=&cmd;
        if(vkQueueSubmit(g.queue,1,&submit,nullptr)!=VK_SUCCESS || vkQueueWaitIdle(g.queue)!=VK_SUCCESS) return false;
        void* raw{};
        if(vkMapMemory(g.device,allocation,0,VK_WHOLE_SIZE,0,&raw)!=VK_SUCCESS) return false;
        const unsigned char expected[]={255,0,0,255,0,255,0,255};
        bool ok=full?bool(g.released.write(static_cast<const char*>(raw),std::streamsize(b.size))):
                     std::memcmp(expected,raw,sizeof(expected))==0;
        vkUnmapMemory(g.device,allocation);
        if(!ok) std::fprintf(stderr,"[test XR] per-eye pixel mismatch at frame %u\n",g.frame);
        return ok;
    };
    const bool valid=verify();
    if(pool)vkDestroyCommandPool(g.device,pool,nullptr);
    vkDestroyBuffer(g.device,buffer,nullptr);
    if(allocation)vkFreeMemory(g.device,allocation,nullptr);
    return valid;
}

XrResult XRAPI_CALL xrEndFrame(XrSession,const XrFrameEndInfo* info) {
    REQUIRE(info->displayTime==sampleTime() && info->environmentBlendMode==XR_ENVIRONMENT_BLEND_MODE_OPAQUE);
    const bool focused=!g.variable || g.state==XR_SESSION_STATE_FOCUSED;
    REQUIRE(g.synchronized==focused);
    if(!focused || (g.handsRun && g.frame==11)) REQUIRE(!g.poseMask && !g.floatMask);
    else REQUIRE(g.poseMask==3 && g.floatMask==3);
    if(g.trace.is_open()) {
        traceHeader("frame");
        if(g.variable) g.trace<<",\"periodNs\":"<<displayPeriod(g.frame)<<",\"focus\":"<<focused
                              <<",\"restarted\":"<<g.restarted<<",\"layers\":"<<info->layerCount;
        g.trace<<",\"poseMask\":"<<g.poseMask<<",\"gripMask\":"<<g.floatMask
               <<",\"pulseMask\":"<<g.pulseMask<<",\"stopMask\":"<<g.stopMask<<"}\n";
        g.trace.flush();
        REQUIRE(g.trace.good());
    }
    if(g.handsRun && !g.noHaptics && !g.application) {
        if(g.frame==3) REQUIRE(g.pulseMask==1 && g.stopMask==2 && g.pulsing[0]);
        if(g.frame==4) REQUIRE(g.stopMask==1 && !g.pulsing[0]);
        if(g.frame==7) REQUIRE(g.stopMask==2 && !g.pulsing[1]);
        if(g.frame==10) REQUIRE(g.pulseMask==3 && g.pulsing[0] && g.pulsing[1]);
        if(g.frame==19) REQUIRE(g.stopMask==1 && !g.pulsing[0]);
    }
    const bool aborted=(!g.steady && g.validation && g.frame==10) ||
                       (!g.asyncPlayback && g.released.is_open() && g.frame==4);
    const bool empty=aborted || (!g.steady && (g.frame==2 || g.frame==3)) ||
                     (g.asyncPlayback && (g.frame==9 || g.frame==10)) || hidden();
    if(empty) {
        REQUIRE(!info->layerCount && g.phase==(aborted?Phase::Released:Phase::Begun));
    } else {
        REQUIRE(g.phase==Phase::Released && info->layerCount==1);
        const auto& layer=*reinterpret_cast<const XrCompositionLayerProjection*>(info->layers[0]);
        REQUIRE(layer.type==XR_TYPE_COMPOSITION_LAYER_PROJECTION && layer.space==g.local && layer.viewCount==2);
        for(unsigned i=0;i<2;i++) {
            const auto& view=layer.views[i];
            REQUIRE(view.type==XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW && view.subImage.swapchain==g.swap);
            REQUIRE(view.subImage.imageArrayIndex==i && view.subImage.imageRect.extent.width==width &&
                    view.subImage.imageRect.extent.height==height);
            REQUIRE(std::memcmp(&g.views[i].pose,&view.pose,sizeof(XrPosef))==0 &&
                    std::memcmp(&g.views[i].fov,&view.fov,sizeof(XrFovf))==0);
        }
        if(g.validation || g.released.is_open()) REQUIRE(checkStereoPixels());
    }
    g.phase=Phase::Idle;
    return XR_SUCCESS;
}

XrResult XRAPI_CALL xrGetInstanceProcAddr(XrInstance,const char* name,PFN_xrVoidFunction* out) {
    if(!out || !name) return XR_ERROR_VALIDATION_FAILURE;
#define ENTRY(fn) static_assert(std::is_same_v<decltype(&fn),PFN_##fn>); \
    if(std::strcmp(name,#fn)==0) { *out=reinterpret_cast<PFN_xrVoidFunction>(&fn); return XR_SUCCESS; }
    ENTRY(xrGetInstanceProcAddr)
    ENTRY(xrEnumerateInstanceExtensionProperties)
    ENTRY(xrCreateInstance)
    ENTRY(xrDestroyInstance)
    ENTRY(xrResultToString)
    ENTRY(xrGetInstanceProperties)
    ENTRY(xrGetSystem)
    ENTRY(xrGetVulkanGraphicsRequirements2KHR)
    ENTRY(xrEnumerateViewConfigurationViews)
    ENTRY(xrEnumerateEnvironmentBlendModes)
    ENTRY(xrCreateVulkanInstanceKHR)
    ENTRY(xrGetVulkanGraphicsDevice2KHR)
    ENTRY(xrCreateVulkanDeviceKHR)
    ENTRY(xrCreateSession)
    ENTRY(xrDestroySession)
    ENTRY(xrCreateReferenceSpace)
    ENTRY(xrDestroySpace)
    ENTRY(xrStringToPath)
    ENTRY(xrCreateActionSet)
    ENTRY(xrCreateAction)
    ENTRY(xrSuggestInteractionProfileBindings)
    ENTRY(xrAttachSessionActionSets)
    ENTRY(xrCreateActionSpace)
    ENTRY(xrDestroyActionSet)
    ENTRY(xrEnumerateSwapchainFormats)
    ENTRY(xrCreateSwapchain)
    ENTRY(xrEnumerateSwapchainImages)
    ENTRY(xrDestroySwapchain)
    ENTRY(xrPollEvent)
    ENTRY(xrBeginSession)
    ENTRY(xrEndSession)
    ENTRY(xrWaitFrame)
    ENTRY(xrBeginFrame)
    ENTRY(xrLocateViews)
    ENTRY(xrGetCurrentInteractionProfile)
    ENTRY(xrEnumerateBoundSourcesForAction)
    ENTRY(xrApplyHapticFeedback)
    ENTRY(xrStopHapticFeedback)
    ENTRY(xrSyncActions)
    ENTRY(xrGetActionStatePose)
    ENTRY(xrGetActionStateFloat)
    ENTRY(xrLocateSpace)
    ENTRY(xrAcquireSwapchainImage)
    ENTRY(xrWaitSwapchainImage)
    ENTRY(xrReleaseSwapchainImage)
    ENTRY(xrEndFrame)
#undef ENTRY
    *out=nullptr;
    return XR_ERROR_FUNCTION_UNSUPPORTED;
}
} // namespace test

#if defined(_WIN32)
#define TEST_EXPORT __declspec(dllexport)
#else
#define TEST_EXPORT __attribute__((visibility("default")))
#endif
extern "C" TEST_EXPORT XrResult XRAPI_CALL xrNegotiateLoaderRuntimeInterface(
    const XrNegotiateLoaderInfo* loader,XrNegotiateRuntimeRequest* runtime) {
    if(!loader || !runtime || loader->structType!=XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
       runtime->structType!=XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST ||
       loader->minInterfaceVersion>XR_CURRENT_LOADER_RUNTIME_VERSION ||
       loader->maxInterfaceVersion<XR_CURRENT_LOADER_RUNTIME_VERSION) return XR_ERROR_INITIALIZATION_FAILED;
    runtime->runtimeApiVersion=XR_API_VERSION_1_0;
    runtime->runtimeInterfaceVersion=XR_CURRENT_LOADER_RUNTIME_VERSION;
    runtime->getInstanceProcAddr=test::xrGetInstanceProcAddr;
    return XR_SUCCESS;
}
