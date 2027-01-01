#include "XrHost.hpp"
#include "gpu/DriverCall.hpp"
#include "XrMath.hpp"

#if defined(XR_USE_PLATFORM_WIN32)
#include <windows.h>
#include <unknwn.h>
#endif
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <utility>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace studio {
namespace {
constexpr auto stereo=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
constexpr auto hmdType=XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
constexpr XrPosef identity{{0,0,0,1},{0,0,0}};

void verify(XrResult result,const char* fn,XrInstance instance=XR_NULL_HANDLE) {
    if(XR_SUCCEEDED(result)) return;
    char message[XR_MAX_RESULT_STRING_SIZE]{};
    if(instance) xrResultToString(instance,result,message);
    std::string reason=std::string(fn)+" failed (OpenXR "+std::to_string(int(result))+") "+message;
    if(result==XR_ERROR_RUNTIME_UNAVAILABLE || (!instance && result==XR_ERROR_INITIALIZATION_FAILED))
        reason+=". No usable OpenXR runtime. Install/activate your headset runtime or start in desktop mode.";
    if(result==XR_ERROR_FORM_FACTOR_UNAVAILABLE || result==XR_ERROR_FORM_FACTOR_UNSUPPORTED)
        reason+=". No HMD available. Check the headset connection or use desktop mode.";
    throw std::runtime_error(reason);
}

template<class T> T getProc(XrInstance instance,const char* name) {
    PFN_xrVoidFunction fn{};
    verify(xrGetInstanceProcAddr(instance,name,&fn),name,instance);
    ensure(fn!=nullptr,std::string("OpenXR missing ")+name);
    return reinterpret_cast<T>(fn);
}

template<std::size_t N> void setName(char (&buf)[N],const char* name) {
    const auto n=std::strlen(name);
    ensure(n<N,"OpenXR action name too long");
    std::memcpy(buf,name,n+1);
}

} // namespace

struct XrHost::Impl {
    XrInstance instance{};
    XrSystemId system{};
    XrGraphicsRequirementsVulkan2KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    XrEnvironmentBlendMode blend{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
    Device* vk{};
    XrSession session{};
    XrSpace space{};
    XrActionSet controls{};
    XrAction poseAction{},grabAction{};
    struct Hand {
        ControllerState control;
        std::uint64_t source;
        XrSpace space{};
        XrAction haptic{};
        XrPath profile{};
        XrTime lastPulse{};
        std::chrono::steady_clock::time_point lastSubmission{};
        XrDuration spacing{};
        bool pulsing{};
        explicit Hand(ControllerSide side):control(side),source(side==ControllerSide::Left?1:2) {}
    };
    std::array<Hand,2> hands{Hand(ControllerSide::Left),Hand(ControllerSide::Right)};
    std::array<XrPath,2> paths{};
    XrSwapchain swap{};
    VkFormat colorFormat{VK_FORMAT_UNDEFINED};
    VkExtent2D size{};
    std::vector<Image> images;
    std::array<XrView,2> views{};
    XrSessionState state{XR_SESSION_STATE_UNKNOWN};
    XrFrameState frame{XR_TYPE_FRAME_STATE};
    XrTime recenterAt{};
    std::uint32_t acquiredIndex{};
    StereoView sample;
    gpu::TimelinePoint frameUse{};
    gpu::TimelinePoint lastUse{};
    bool exit{},active{},started{},acquired{},ready{},headTracked{};
    std::uint64_t revision{};
    xrmath::Mapping map;

    void check(XrResult r,const char* name) {
        if(r==XR_SESSION_LOSS_PENDING) exit=true;
        verify(r,name,instance);
    }

    XrPath path(const char* text) {
        XrPath value{};
        check(xrStringToPath(instance,text,&value),"xrStringToPath");
        return value;
    }

    void setHeadValid(bool valid) {
        if(valid!=headTracked) ++revision;
        headTracked=valid;
    }
    HapticResult hapticStatus(XrResult result,HapticResult ok) {
        if(result==XR_SUCCESS) return ok;
        if(result==XR_SESSION_NOT_FOCUSED) return HapticResult::Unfocused;
        if(result==XR_ERROR_PATH_UNSUPPORTED || result==XR_ERROR_FEATURE_UNSUPPORTED ||
           result==XR_ERROR_FUNCTION_UNSUPPORTED) return HapticResult::Unavailable;
        if(result==XR_SESSION_LOSS_PENDING) exit=true;
        std::fprintf(stderr,"OpenXR haptic request failed (%d)\n",int(result));
        return HapticResult::Failed;
    }

    HapticResult stopPulse(unsigned i) {
        if(i>=hands.size()) return HapticResult::Invalid;
        auto& h=hands[i];
        const bool pending=std::exchange(h.pulsing,false);
        if(!session || !h.haptic || !active || exit) return HapticResult::Unavailable;
        if(state!=XR_SESSION_STATE_FOCUSED) return HapticResult::Unfocused;
        if(!pending) return HapticResult::Stopped;
        XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
        info.action=h.haptic;
        info.subactionPath=paths[i];
        return hapticStatus(xrStopHapticFeedback(session,&info),HapticResult::Stopped);
    }

    HapticResult pulse(unsigned i,float amplitude,float seconds,float frequency) {
        if(i>=hands.size() || !(amplitude>0.f && amplitude<=1.f) ||
           !(seconds>=.001f && seconds<=.080f) || !(frequency>=0.f && frequency<=320.f))
            return HapticResult::Invalid;
        auto& h=hands[i];
        const auto& input=h.control.sample();
        if(!session || !h.haptic || !active || exit) return HapticResult::Unavailable;
        if(state!=XR_SESSION_STATE_FOCUSED || !input.focused) return HapticResult::Unfocused;
        if(!input.tracked) return HapticResult::Untracked;
        const auto now=input.predictedDisplayNs;
        // Output requests start immediately. A discontinuity in predicted display
        // timing must never permit a burst in actual monotonic host time.
        if(h.lastPulse && ((now>=h.lastPulse && now-h.lastPulse<h.spacing) ||
           std::chrono::steady_clock::now()-h.lastSubmission<std::chrono::nanoseconds(h.spacing)))
            return HapticResult::Limited;
        // An unbound action may return XR_SUCCESS even with no physical destination.
        // Separate actions prevent the other hand's pulse from being replaced.
        XrBoundSourcesForActionEnumerateInfo query{XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO};
        query.action=h.haptic;
        std::uint32_t count{};
        const auto available=xrEnumerateBoundSourcesForAction(session,&query,0,&count,nullptr);
        if(available!=XR_SUCCESS) return hapticStatus(available,HapticResult::Unavailable);
        if(!count) return HapticResult::Unavailable;
        XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
        info.action=h.haptic;
        info.subactionPath=paths[i];
        XrHapticVibration feedback{XR_TYPE_HAPTIC_VIBRATION};
        feedback.amplitude=amplitude;
        feedback.duration=std::llround(double(seconds)*1.e6)*1000;
        feedback.frequency=frequency==0.f?XR_FREQUENCY_UNSPECIFIED:frequency;
        const auto* header=reinterpret_cast<const XrHapticBaseHeader*>(&feedback);
        const auto result=hapticStatus(xrApplyHapticFeedback(session,&info,header),HapticResult::Submitted);
        if(result==HapticResult::Submitted) {
            h.pulsing=true;
            h.lastPulse=now;
            h.lastSubmission=std::chrono::steady_clock::now();
            h.spacing=std::max<XrDuration>(25'000'000,2*feedback.duration);
        }
        return result;
    }

    void publish(unsigned i,ControllerReading reading) {
        auto& h=hands[i];
        reading.source=h.source;
        const auto old=h.control.sample();
        const auto updated=h.control.update(reading);
        if(old.tracked!=updated.tracked) ++revision;
        if(h.pulsing && (!updated.tracked || old.source!=updated.source)) (void)stopPulse(i);
    }

    void invalidateControllers() {
        for(unsigned i=0;i<2;++i) {
            auto& h=hands[i];
            h.source+=2;
            if(h.pulsing) (void)stopPulse(i);
        }
    }

    void quietControllers() {
        for(unsigned i=0;i<2;++i) publish(i,{});
    }

    void init() {
        ensure(!instance,"OpenXR instance is already initialized");
        std::uint32_t n{};
        verify(xrEnumerateInstanceExtensionProperties(nullptr,0,&n,nullptr),"xrEnumerateInstanceExtensionProperties");
        std::vector<XrExtensionProperties> exts(n,{XR_TYPE_EXTENSION_PROPERTIES});
        verify(xrEnumerateInstanceExtensionProperties(nullptr,n,&n,exts.data()),"xrEnumerateInstanceExtensionProperties");
        const char* vulkan=XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME;
        ensure(std::any_of(exts.begin(),exts.end(),[&](auto& e){return std::strcmp(e.extensionName,vulkan)==0;}),
               "The active OpenXR runtime does not expose XR_KHR_vulkan_enable2. Use a compatible HMD runtime or desktop mode.");
        XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
        setName(ci.applicationInfo.applicationName,"Stereo Studio");
        setName(ci.applicationInfo.engineName,"Studio");
        ci.applicationInfo.applicationVersion=1;
        ci.applicationInfo.engineVersion=1;
        ci.applicationInfo.apiVersion=XR_API_VERSION_1_0;
        ci.enabledExtensionCount=1;
        ci.enabledExtensionNames=&vulkan;
        verify(xrCreateInstance(&ci,&instance),"xrCreateInstance");
        XrSystemGetInfo info{XR_TYPE_SYSTEM_GET_INFO};
        info.formFactor=hmdType;
        check(xrGetSystem(instance,&info,&system),"xrGetSystem");
        auto getRequirements=getProc<PFN_xrGetVulkanGraphicsRequirements2KHR>(instance,"xrGetVulkanGraphicsRequirements2KHR");
        check(getRequirements(instance,system,&requirements),"xrGetVulkanGraphicsRequirements2KHR");
        check(xrEnumerateViewConfigurationViews(instance,system,stereo,0,&n,nullptr),"xrEnumerateViewConfigurationViews");
        ensure(n==2,"OpenXR PRIMARY_STEREO requires exactly two views");
        std::array<XrViewConfigurationView,2> v{{{XR_TYPE_VIEW_CONFIGURATION_VIEW},{XR_TYPE_VIEW_CONFIGURATION_VIEW}}};
        check(xrEnumerateViewConfigurationViews(instance,system,stereo,2,&n,v.data()),"xrEnumerateViewConfigurationViews");
        size.width=std::min({v[0].maxImageRectWidth,v[1].maxImageRectWidth,
                             std::max(v[0].recommendedImageRectWidth,v[1].recommendedImageRectWidth)});
        size.height=std::min({v[0].maxImageRectHeight,v[1].maxImageRectHeight,
                              std::max(v[0].recommendedImageRectHeight,v[1].recommendedImageRectHeight)});
        ensure(size.width && size.height,"OpenXR returned a zero recommended extent");
        check(xrEnumerateEnvironmentBlendModes(instance,system,stereo,0,&n,nullptr),"xrEnumerateEnvironmentBlendModes");
        std::vector<XrEnvironmentBlendMode> modes(n);
        check(xrEnumerateEnvironmentBlendModes(instance,system,stereo,n,&n,modes.data()),"xrEnumerateEnvironmentBlendModes");
        ensure(!modes.empty(),"OpenXR exposed no environment blend modes");
        if(std::find(modes.begin(),modes.end(),blend)==modes.end()) blend=modes.front();
        XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
        check(xrGetInstanceProperties(instance,&props),"xrGetInstanceProperties");
        std::fprintf(stderr,"OpenXR %s %u.%u, stereo %u x %u, Vulkan enable2\n",props.runtimeName,
                     unsigned(XR_VERSION_MAJOR(props.runtimeVersion)),unsigned(XR_VERSION_MINOR(props.runtimeVersion)),
                     size.width,size.height);
    }

    void actions() {
        constexpr const char* users[]{"/user/hand/left","/user/hand/right"};
        paths={path(users[0]),path(users[1])};
        XrActionSetCreateInfo info{XR_TYPE_ACTION_SET_CREATE_INFO};
        setName(info.actionSetName,"interaction");
        setName(info.localizedActionSetName,"Object interaction");
        check(xrCreateActionSet(instance,&info,&controls),"xrCreateActionSet");
        auto action=[&](XrAction& a,const char* label,const char* localized,XrActionType type,int side=-1) {
            XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
            ai.actionType=type;
            setName(ai.actionName,label);
            setName(ai.localizedActionName,localized);
            ai.countSubactionPaths=side<0?2:1;
            ai.subactionPaths=side<0?paths.data():&paths[side];
            const auto result=xrCreateAction(controls,&ai,&a);
            if(type==XR_ACTION_TYPE_VIBRATION_OUTPUT && result==XR_ERROR_FEATURE_UNSUPPORTED) {
                a={};
                return;
            }
            check(result,"xrCreateAction");
        };
        action(poseAction,"controller","Grip pose",XR_ACTION_TYPE_POSE_INPUT);
        action(grabAction,"grab","Grab",XR_ACTION_TYPE_FLOAT_INPUT);
        action(hands[0].haptic,"feedback_left","Left hand feedback",XR_ACTION_TYPE_VIBRATION_OUTPUT,0);
        action(hands[1].haptic,"feedback_right","Right hand feedback",XR_ACTION_TYPE_VIBRATION_OUTPUT,1);
        const auto suggestion=[&](const char* profile,const char* button) {
            std::array<XrActionSuggestedBinding,6> bindings{};
            std::uint32_t n{};
            for(unsigned i=0;i<2;++i) {
                bindings[n++]={poseAction,path((std::string(users[i])+"/input/grip/pose").c_str())};
                bindings[n++]={grabAction,path((std::string(users[i])+button).c_str())};
            }
            for(unsigned i=0;i<2;++i) if(hands[i].haptic)
                bindings[n++]={hands[i].haptic,path((std::string(users[i])+"/output/haptic").c_str())};
            XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            sb.interactionProfile=path(profile);
            sb.countSuggestedBindings=n;
            sb.suggestedBindings=bindings.data();
            auto result=xrSuggestInteractionProfileBindings(instance,&sb);
            if(result==XR_ERROR_PATH_UNSUPPORTED && n>4) {
                // Keep the input paths if a runtime accepts this profile without haptics.
                sb.countSuggestedBindings=4;
                result=xrSuggestInteractionProfileBindings(instance,&sb);
            }
            if(result!=XR_ERROR_PATH_UNSUPPORTED) check(result,"xrSuggestInteractionProfileBindings");
        };
        suggestion("/interaction_profiles/khr/simple_controller","/input/select/click");
        suggestion("/interaction_profiles/oculus/touch_controller","/input/squeeze/value");
        suggestion("/interaction_profiles/valve/index_controller","/input/squeeze/force");
        suggestion("/interaction_profiles/microsoft/motion_controller","/input/squeeze/click");
        suggestion("/interaction_profiles/htc/vive_controller","/input/trigger/value");
        XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        attach.countActionSets=1;
        attach.actionSets=&controls;
        check(xrAttachSessionActionSets(session,&attach),"xrAttachSessionActionSets");
        XrActionSpaceCreateInfo ac{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        ac.action=poseAction;
        ac.poseInActionSpace=identity;
        for(unsigned i=0;i<2;++i) {
            ac.subactionPath=paths[i];
            check(xrCreateActionSpace(session,&ac,&hands[i].space),"xrCreateActionSpace");
        }
    }

    void attach(Device& d) {
        ensure(instance && !session,"OpenXR session requires an initialized instance");
        vk=&d;
        XrGraphicsBindingVulkan2KHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
        binding.instance=d.instance;
        binding.physicalDevice=d.gpu;
        binding.device=d.dev;
        binding.queueFamilyIndex=d.family;
        binding.queueIndex=0;
        XrSessionCreateInfo sc{XR_TYPE_SESSION_CREATE_INFO};
        sc.next=&binding;
        sc.systemId=system;
        check(xrCreateSession(instance,&sc,&session),"xrCreateSession");
        XrReferenceSpaceCreateInfo rc{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        rc.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_LOCAL;
        rc.poseInReferenceSpace=identity;
        check(xrCreateReferenceSpace(session,&rc,&space),"xrCreateReferenceSpace(LOCAL)");
        actions();
        std::uint32_t n{};
        check(xrEnumerateSwapchainFormats(session,0,&n,nullptr),"xrEnumerateSwapchainFormats");
        std::vector<std::int64_t> formats(n);
        check(xrEnumerateSwapchainFormats(session,n,&n,formats.data()),"xrEnumerateSwapchainFormats");
        for(auto fmt:{VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_B8G8R8A8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_B8G8R8A8_UNORM}) {
            if(std::find(formats.begin(),formats.end(),std::int64_t(fmt))==formats.end()) continue;
            VkFormatProperties props{};
            vkGetPhysicalDeviceFormatProperties(d.gpu,fmt,&props);
            if(!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) continue;
            colorFormat=fmt;
            break;
        }
        ensure(colorFormat!=VK_FORMAT_UNDEFINED,"OpenXR exposes no usable RGBA8/BGRA8 color attachment");
        XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        ci.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
        ci.format=colorFormat;
        ci.sampleCount=1;
        ci.width=size.width;
        ci.height=size.height;
        ci.faceCount=1;
        ci.arraySize=2;
        ci.mipCount=1;
        check(xrCreateSwapchain(session,&ci,&swap),"xrCreateSwapchain(stereo array)");
        check(xrEnumerateSwapchainImages(swap,0,&n,nullptr),"xrEnumerateSwapchainImages");
        ensure(n>0,"OpenXR swapchain contains no images");
        std::vector<XrSwapchainImageVulkan2KHR> handles(n,{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
        check(xrEnumerateSwapchainImages(swap,n,&n,reinterpret_cast<XrSwapchainImageBaseHeader*>(handles.data())),
              "xrEnumerateSwapchainImages(Vulkan)");
        images.reserve(n);
        for(const auto& h:handles) {
            ensure(h.image!=VK_NULL_HANDLE,"OpenXR supplied an empty swapchain image");
            images.emplace_back(d.external(h.image,size,colorFormat,2));
        }
    }

    void poll() {
        while(!exit) {
            XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
            const auto r=xrPollEvent(instance,&event);
            if(r==XR_EVENT_UNAVAILABLE) return;
            check(r,"xrPollEvent");
            if(event.type==XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
                exit=true;
                active=false;
            } else if(event.type==XR_TYPE_EVENT_DATA_EVENTS_LOST) {
                // Unknown ownership transitions may have been skipped.
                invalidateControllers();
                ++revision;
            } else if(event.type==XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
                const auto& change=reinterpret_cast<const XrEventDataInteractionProfileChanged&>(event);
                if(change.session!=session) continue;
                for(unsigned i=0;i<2;++i) {
                    XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE};
                    const auto result=xrGetCurrentInteractionProfile(session,paths[i],&profile);
                    if(result==XR_ERROR_PATH_UNSUPPORTED) profile.interactionProfile=XR_NULL_PATH;
                    else check(result,"xrGetCurrentInteractionProfile");
                    if(profile.interactionProfile!=hands[i].profile) {
                        hands[i].profile=profile.interactionProfile;
                        hands[i].source+=2;
                    }
                }
            } else if(event.type==XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
                const auto& change=reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(event);
                if(change.session==session && change.referenceSpaceType==XR_REFERENCE_SPACE_TYPE_LOCAL)
                    recenterAt=change.changeTime;
            } else if(event.type==XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                const auto& change=reinterpret_cast<const XrEventDataSessionStateChanged&>(event);
                if(change.session!=session) continue;
                if(state==XR_SESSION_STATE_FOCUSED && change.state!=state) invalidateControllers();
                state=change.state;
                if(state==XR_SESSION_STATE_READY && !active) {
                    XrSessionBeginInfo info{XR_TYPE_SESSION_BEGIN_INFO};
                    info.primaryViewConfigurationType=stereo;
                    check(xrBeginSession(session,&info),"xrBeginSession");
                    active=true;
                    map.calibrated=false;
                    ++revision;
                } else if(state==XR_SESSION_STATE_STOPPING && active) {
                    check(xrEndSession(session),"xrEndSession");
                    active=false;
                    setHeadValid(false);
                } else if(state==XR_SESSION_STATE_EXITING || state==XR_SESSION_STATE_LOSS_PENDING) {
                    exit=true;
                    active=false;
                    setHeadValid(false);
                }
            }
        }
    }

    void readControllers() {
        bool focused=state==XR_SESSION_STATE_FOCUSED && !exit;
        double syncSeconds{};
        if(focused) {
            XrActiveActionSet set{controls,XR_NULL_PATH};
            XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
            sync.countActiveActionSets=1;
            sync.activeActionSets=&set;
            const auto result=xrSyncActions(session,&sync);
            const auto observed=std::chrono::steady_clock::now();
            check(result,"xrSyncActions");
            focused=result==XR_SUCCESS && !exit;
            if(focused) syncSeconds=std::chrono::duration<double>(observed.time_since_epoch()).count();
        }
        // One sync interval for both subactions. A raw grip may remain active while the
        // pose is inferred or absent. Keep it for recording, never for logical control.
        std::array<ControllerReading,2> samples{};
        for(unsigned i=0;i<2;++i) {
            auto& reading=samples[i];
            reading.focused=focused;
            reading.syncSeconds=syncSeconds;
            reading.predictedDisplayNs=frame.predictedDisplayTime;
            if(!focused) continue;
            XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
            gi.subactionPath=paths[i];
            gi.action=grabAction;
            XrActionStateFloat value{XR_TYPE_ACTION_STATE_FLOAT};
            check(xrGetActionStateFloat(session,&gi,&value),"xrGetActionStateFloat");
            reading.gripActive=value.isActive!=XR_FALSE;
            reading.gripValue=value.currentState;
            reading.gripChanged=value.changedSinceLastSync!=XR_FALSE;
            reading.gripChangeNs=value.lastChangeTime;
            gi.action=poseAction;
            XrActionStatePose pose{XR_TYPE_ACTION_STATE_POSE};
            check(xrGetActionStatePose(session,&gi,&pose),"xrGetActionStatePose");
            if(!pose.isActive || !map.calibrated) continue;
            XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
            check(xrLocateSpace(hands[i].space,space,frame.predictedDisplayTime,&loc),"xrLocateSpace(grip)");
            constexpr auto valid=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT;
            constexpr auto tracked=XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT|XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
            if((loc.locationFlags&valid)!=valid || !xrmath::validPose(loc.pose)) continue;
            reading.poseValid=true;
            reading.tracked=headTracked && (loc.locationFlags&tracked)==tracked;
            reading.position=map.point(loc.pose);
            reading.orientation=map.pose(loc.pose);
        }
        if(exit) quietControllers();
        else for(unsigned i=0;i<2;++i) publish(i,samples[i]);
    }

    bool begin(StereoView& output) {
        if(!session || started) throw std::runtime_error("OpenXR begin outside attached session or missing end");
        poll();
        if(exit || !active) {quietControllers();return false;}
        XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
        frame={XR_TYPE_FRAME_STATE};
        check(gpu::driverWait(*vk,"xrWaitFrame",[&]{return xrWaitFrame(session,&wi,&frame);}),
              "xrWaitFrame");
        XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
        check(gpu::queueCall(*vk,"xrBeginFrame",[&]{
            return xrBeginFrame(session,&bi);
        }),"xrBeginFrame");
        started=true;
        if(exit) {
            quietControllers();
            setHeadValid(false);
            end(false);
            return false;
        }
        XrViewLocateInfo vi{XR_TYPE_VIEW_LOCATE_INFO};
        vi.viewConfigurationType=stereo;
        vi.displayTime=frame.predictedDisplayTime;
        vi.space=space;
        XrViewState vs{XR_TYPE_VIEW_STATE};
        std::uint32_t n{};
        for(auto& v:views) v={XR_TYPE_VIEW};
        check(xrLocateViews(session,&vi,&vs,2,&n,views.data()),"xrLocateViews");
        constexpr auto required=XR_VIEW_STATE_POSITION_VALID_BIT|XR_VIEW_STATE_ORIENTATION_VALID_BIT;
        if(n!=2 || (vs.viewStateFlags&required)!=required ||
           !xrmath::validPose(views[0].pose) || !xrmath::validPose(views[1].pose)) {
            setHeadValid(false);
            readControllers();
            end(false);
            return false;
        }
        // Still render the valid runtime estimate, but reset history and input on loss of tracking.
        constexpr auto tracked=XR_VIEW_STATE_POSITION_TRACKED_BIT|XR_VIEW_STATE_ORIENTATION_TRACKED_BIT;
        setHeadValid((vs.viewStateFlags&tracked)==tracked);
        if(recenterAt && frame.predictedDisplayTime>=recenterAt) {
            recenterAt=0;
            map.calibrated=false;
            invalidateControllers();
            ++revision;
        }
        if(!map.calibrated && headTracked) {
            map.origin=.5f*(xrmath::position(views[0].pose)+xrmath::position(views[1].pose));
            map.calibrated=true;
        }
        readControllers();
        if(!frame.shouldRender || exit || !map.calibrated) {
            end(false);
            return false;
        }
        for(unsigned i=0;i<2;i++) {
            output.eye[i]=map.point(views[i].pose);
            output.vp[i]=xrmath::projection(views[i].fov,output.nearPlane,output.farPlane)*map.view(views[i].pose);
        }
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        check(gpu::queueCall(*vk,"xrAcquireSwapchainImage",[&]{
            return xrAcquireSwapchainImage(swap,&ai,&acquiredIndex);
        }),"xrAcquireSwapchainImage");
        acquired=true;
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout=XR_INFINITE_DURATION;
        const auto waited=gpu::driverWait(*vk,"xrWaitSwapchainImage",[&]{
            return xrWaitSwapchainImage(swap,&wait);
        });
        check(waited,"xrWaitSwapchainImage");
        if(waited==XR_TIMEOUT_EXPIRED) throw std::runtime_error("OpenXR timed out despite infinite swapchain wait");
        ready=true;
        if(acquiredIndex>=images.size()) throw std::runtime_error("OpenXR swapchain image index out of range");
        return true;
    }

    void end(bool drew) {
        if(!started) {
            if(drew) throw std::runtime_error("OpenXR end(true) without a drawable frame");
            return;
        }
        const bool haveImage=ready && acquired && acquiredIndex<images.size();
        const bool validLayout=haveImage && images[acquiredIndex].layout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        if(ready && acquired) {
            // Every asynchronous application use has been submitted at
            // this boundary. The layout recovery below waits for its own
            // command or retains the interrupted owner with the device.
            if(haveImage)lastUse=frameUse?frameUse:vk->submittedPoint();
            if(haveImage && !validLayout) {
                // An aborted frame still has to return a color attachment to the runtime.
                vk->immediate([&](VkCommandBuffer cmd) {
                    images[acquiredIndex].to(cmd,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
                });
            }
            XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            check(gpu::queueCall(*vk,"xrReleaseSwapchainImage",[&]{
                ready=acquired=false;
                return xrReleaseSwapchainImage(swap,&ri);
            }),"xrReleaseSwapchainImage");
        }
        std::array<XrCompositionLayerProjectionView,2> projection{};
        for(std::uint32_t i=0;i<2;i++) {
            auto& proj=projection[i];
            proj={XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            proj.pose=views[i].pose;
            proj.fov=views[i].fov;
            proj.subImage.swapchain=swap;
            proj.subImage.imageRect.extent={std::int32_t(size.width),std::int32_t(size.height)};
            proj.subImage.imageArrayIndex=i;
        }
        XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        layer.space=space;
        layer.viewCount=2;
        layer.views=projection.data();
        auto* base=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
        XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO};
        info.displayTime=frame.predictedDisplayTime;
        info.environmentBlendMode=blend;
        if(drew && validLayout) {
            info.layerCount=1;
            info.layers=&base;
        }
        started=false;
        check(gpu::queueCall(*vk,"xrEndFrame",[&]{
            return xrEndFrame(session,&info);
        }),"xrEndFrame");
        if(drew && !validLayout) throw std::runtime_error("OpenXR requires both layers in VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL");
    }

    VkResult stop() noexcept {
        if(started&&vk&&vk->failedSubmissions.status()==VK_SUCCESS) {
            try { end(false); } catch(const std::exception& e) {std::fprintf(stderr,"XR cleanup: %s\n",e.what());}
        }
        if(!vk||images.empty())return VK_SUCCESS;
        // A failed command can still own a view or an acquired layout.
        // In that case keep the session with the other interrupted owners.
        if(vk->failedSubmissions.status()!=VK_SUCCESS)return VK_NOT_READY;
        return lastUse?vk->finish(lastUse):VK_SUCCESS;
    }
    void detach()noexcept{
        lastUse={};
        images.clear();
        if(swap) xrDestroySwapchain(swap);
        if(session) {
            invalidateControllers();
            quietControllers();
            for(auto& hand:hands) {
                if(hand.space) xrDestroySpace(hand.space);
                hand.space={}; hand.haptic={}; hand.profile={}; hand.lastPulse={}; hand.spacing={};
            }
        }
        if(space) xrDestroySpace(space);
        if(session) xrDestroySession(session);
        if(controls) xrDestroyActionSet(controls);
        controls={}; session={}; paths={}; space={}; swap={}; vk=nullptr;
        poseAction={}; grabAction={};
        started=ready=active=acquired=false;
        state=XR_SESSION_STATE_UNKNOWN;
        colorFormat=VK_FORMAT_UNDEFINED;
        recenterAt=0;
        setHeadValid(false);
    }

    ~Impl() {
        detach();
        if(instance) xrDestroyInstance(instance);
    }
};

XrHost::XrHost():impl(std::make_unique<Impl>()) {}
XrHost::~XrHost(){close();}
VkResult XrHost::close()noexcept{
    if(!impl)return VK_SUCCESS;
    const auto result=impl->stop();
    if(!gpu::terminal(result)){
        auto& failures=impl->vk->failedSubmissions;
        std::get<0>(retained->owned).swap(impl);
        impl->exit=true;
        gpu::retain(failures,retained,result);
    }else impl->detach();
    return result;
}
void XrHost::init() { impl->init(); }
void XrHost::createVkInstance(VkInstanceCreateInfo& info,VkInstance& instance) {
    ensure(impl->instance && info.pApplicationInfo,"OpenXR must be initialized and given a Vulkan API version");
    const auto& app=*info.pApplicationInfo;
    const auto version=XR_MAKE_VERSION(VK_API_VERSION_MAJOR(app.apiVersion),VK_API_VERSION_MINOR(app.apiVersion),0);
    const auto min=impl->requirements.minApiVersionSupported;
    ensure(version>=XR_MAKE_VERSION(XR_VERSION_MAJOR(min),XR_VERSION_MINOR(min),0),
           "Requested Vulkan version is below the OpenXR runtime minimum");
    if(version>impl->requirements.maxApiVersionSupported)
        std::fprintf(stderr,"OpenXR: requested Vulkan version exceeds the runtime's tested range\n");
    XrVulkanInstanceCreateInfoKHR ci{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    ci.systemId=impl->system;
    ci.pfnGetInstanceProcAddr=vkGetInstanceProcAddr;
    ci.vulkanCreateInfo=&info;
    auto fn=getProc<PFN_xrCreateVulkanInstanceKHR>(impl->instance,"xrCreateVulkanInstanceKHR");
    VkResult result=VK_ERROR_INITIALIZATION_FAILED;
    impl->check(fn(impl->instance,&ci,&instance,&result),"xrCreateVulkanInstanceKHR");
    checkResult(result,"OpenXR vkCreateInstance");
}
VkPhysicalDevice XrHost::physicalDevice(VkInstance instance) {
    auto fn=getProc<PFN_xrGetVulkanGraphicsDevice2KHR>(impl->instance,"xrGetVulkanGraphicsDevice2KHR");
    XrVulkanGraphicsDeviceGetInfoKHR query{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    query.systemId=impl->system;
    query.vulkanInstance=instance;
    VkPhysicalDevice device{};
    impl->check(fn(impl->instance,&query,&device),"xrGetVulkanGraphicsDevice2KHR");
    ensure(device!=VK_NULL_HANDLE,"OpenXR did not provide a physical device");
    return device;
}
void XrHost::createVkDevice(VkPhysicalDevice gpu,VkDeviceCreateInfo& info,VkDevice& device) {
    auto fn=getProc<PFN_xrCreateVulkanDeviceKHR>(impl->instance,"xrCreateVulkanDeviceKHR");
    XrVulkanDeviceCreateInfoKHR ci{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    ci.systemId=impl->system;
    ci.pfnGetInstanceProcAddr=vkGetInstanceProcAddr;
    ci.vulkanPhysicalDevice=gpu;
    ci.vulkanCreateInfo=&info;
    VkResult result=VK_ERROR_INITIALIZATION_FAILED;
    impl->check(fn(impl->instance,&ci,&device,&result),"xrCreateVulkanDeviceKHR");
    checkResult(result,"OpenXR vkCreateDevice");
}
void XrHost::attach(Device& device) {
    ensure(impl&&!impl->vk,"OpenXR host is already attached or retiring");
    retained=std::make_unique<gpu::Backup<std::unique_ptr<Impl>>>(device.dev);
    // Keep the public host in a closed state if its working session has to
    // be transferred. No allocation is possible during emergency shutdown.
    std::get<0>(retained->owned)=std::make_unique<Impl>();
    impl->attach(device);
}
void XrHost::detach() { STUDIO_VK(close()); }
bool XrHost::begin(StereoView& view) {
    impl->frameUse={};
    if(!impl->begin(view))return false;
    impl->sample=view;
    return true;
}
const StereoView& XrHost::views()const { return impl->sample; }
void XrHost::submitted(gpu::TimelinePoint point)noexcept { impl->frameUse=point; }
bool XrHost::closing()const { return impl->exit; }
bool XrHost::running()const { return impl->active && !impl->exit; }
ControllerSample XrHost::controller(ControllerSide side)const {
    const auto i=unsigned(side);
    if(i>=impl->hands.size()) throw std::invalid_argument("Invalid controller hand");
    return impl->hands[i].control.sample();
}
HapticResult XrHost::pulse(ControllerSide side,float amplitude,float durationSeconds,float frequencyHz) {
    return impl->pulse(unsigned(side),amplitude,durationSeconds,frequencyHz);
}
HapticResult XrHost::stopPulse(ControllerSide side) {return impl->stopPulse(unsigned(side));}
bool XrHost::input(glm::vec3& position,bool& grip)const {
    glm::quat rotation;
    return input(position,rotation,grip);
}
bool XrHost::input(glm::vec3& position,glm::quat& orientation,bool& grip)const {
    grip=false;
    const auto sample=controller(ControllerSide::Right);
    if(!sample.tracked || !running()) {
        position={};
        orientation={1,0,0,0};
        return false;
    }
    position=sample.position;
    orientation=sample.orientation;
    grip=sample.grip;
    return true;
}
void XrHost::setOrigin(glm::vec3 headAtZero,float yawRadians) {
    ensure(xrmath::finite(headAtZero) && std::isfinite(yawRadians),"Invalid headset world transform");
    impl->invalidateControllers();
    if(impl->hands[0].control.sample().sequence) impl->quietControllers();
    impl->map.anchor=headAtZero;
    impl->map.rotation=glm::angleAxis(yawRadians,glm::vec3(0,1,0));
    ++impl->revision;
}
std::uint64_t XrHost::trackingRevision()const { return impl->revision; }
std::int64_t XrHost::predictedTimeNs()const { return impl->frame.predictedDisplayTime; }
std::int64_t XrHost::predictedPeriodNs()const { return impl->frame.predictedDisplayPeriod; }
Image& XrHost::output() {
    if(!impl->ready || !impl->acquired) throw std::runtime_error("No current OpenXR color image");
    return impl->images.at(impl->acquiredIndex);
}
void XrHost::end(bool drew) { impl->end(drew); }
VkFormat XrHost::format()const { return impl->colorFormat; }
VkExtent2D XrHost::extent()const { return impl->size; }

} // namespace studio
