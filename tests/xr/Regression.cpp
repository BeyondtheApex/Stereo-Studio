#include "../gpu/StereoTriangle.hpp"
#include "xr/XrHost.hpp"
#include "host/Window.hpp"
#include "xr/XrMath.hpp"
#include <xr_linear.h>

#include <cmath>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace studio;

using Pipeline=studio::gpu::test::StereoTriangle;

bool near(float a,float b) {return std::abs(a-b)<1.e-5f;}
void mathChecks() {
    for(float n:{.01f,.025f,.1f}) for(float farZ:{1.f,45.f,100.f}) {
        for(auto fov:{XrFovf{-.87f,.72f,.68f,-.62f},XrFovf{-.72f,.87f,.68f,-.62f}}) {
            XrMatrix4x4f reference{};
            XrMatrix4x4f_CreateProjectionFov(&reference,GRAPHICS_VULKAN,fov,n,farZ);
            const auto p=xrmath::projection(fov,n,farZ);
            for(int i=0;i<16;i++) ensure(near(reference.m[i],p[i/4][i%4]),"projection differs from OpenXR SDK");
            auto clip=p*glm::vec4(n*std::tan(fov.angleLeft),n*std::tan(fov.angleUp),-n,1);
            clip/=clip.w;
            ensure(near(clip.x,-1) && near(clip.y,-1) && near(clip.z,0),"near corner projection");
            clip=p*glm::vec4(farZ*std::tan(fov.angleRight),farZ*std::tan(fov.angleDown),-farZ,1);
            clip/=clip.w;
            ensure(near(clip.x,1) && near(clip.y,1) && near(clip.z,1),"far corner projection");
        }
    }
    xrmath::Mapping m;
    m.anchor={1,1,1};m.origin={2,0,0};
    m.rotation=glm::angleAxis(glm::radians(90.f),glm::vec3(0,1,0));
    const XrPosef pose{{0,0,0,1},{3,0,0}};
    ensure(glm::length(m.point(pose)-glm::vec3(1,1,0))<1e-5f,"yaw position mapping");
    ensure(glm::length(m.pose(pose)*glm::vec3(0,0,-1)-glm::vec3(-1,0,0))<1e-5f,"yaw rotation mapping");
}

void run(bool unorm,bool compatibility) {
    Device vk;
    XrHost host;
    host.init();
    vk.init(studio::host::bootstrap({},&host),true,UINT32_MAX,compatibility?13:14);
    ensure(vk.api==(compatibility?VK_API_VERSION_1_3:VK_API_VERSION_1_4),"unexpected Vulkan API fallback");
    host.attach(vk);
    ensure(host.extent().width==160 && host.extent().height==96,"unexpected swapchain extent");
    ensure(host.format()==(unorm?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8G8B8A8_SRGB),"format selection");
    host.setOrigin({0,1.52f,1.2f});
    unsigned rendered=0,empty=0;
    {
        Pipeline pipeline(vk);
        pipeline.create(host.format());
        StereoView view;
        for(int i=1;i<=12;i++) {
            const auto before=host.trackingRevision();
            const auto drawable=host.begin(view);
            if(i==12) {
                ensure(host.closing() && !host.running() && !drawable,"EXITING was not consumed");
                break;
            }
            ensure(host.predictedTimeNs()==3000000000ll+11111111ll*i && host.predictedPeriodNs()==11111111,
                   "wrong predicted display time");
            ensure(host.running(),"session stopped before expected transition");
            glm::vec3 pos{};
            glm::quat q{};
            bool grip=true;
            const bool hand=host.input(pos,q,grip);
            ensure(hand==(i!=3 && i!=4 && i!=8 && i!=10),"lost pose not handled");
            ensure(!grip,"held input re-acquired after tracking loss");
            const auto sample=host.controller(ControllerSide::Right);
            ensure(sample.tracked==hand && sample.grip==grip && sample.sequence==unsigned(i),"legacy right-hand view");
            if(i==5 || i==6) ensure(!sample.armed && sample.gripValue>.38f,"missing raw recovery pressure");
            if(i==3 || i==4 || i==5 || i==7 || i==8 || i>=9) ensure(host.trackingRevision()>before,"history not invalidated");
            if(i==2 || i==3) {
                ensure(!drawable,"rendering untracked/skipped frame");
                ++empty;
                continue;
            }
            ensure(drawable,"unexpected frame skip");
            const float origin=i<7?0.f:i<9?.06f:.08f;
            const auto middle=(view.eye[1]+view.eye[0])*.5f;
            ensure(near(middle.x,.01f*(i-1)-origin) && near(middle.y,1.52f) && near(middle.z,1.2f),"head translation or recenter");
            ensure(near(view.eye[1].x-view.eye[0].x,.064f),"wrong eye separation");
            if(hand) {
                ensure(near(pos.x,.25f-origin) && near(pos.y,1.02f) && near(pos.z,.60f),"grip world transform");
                ensure(near(q.w,.70710678f) && near(q.y,.70710678f),"grip orientation");
            }
            ensure(host.output().layers==2,"single-layer image");
            if(i==10) {
                host.end(false);
                ++empty;
            } else {
                pipeline.draw(host.output());
                host.end(true);
                ++rendered;
            }
        }
    }
    ensure(rendered==8 && empty==3,"incorrect frame accounting");
    host.detach();
    host.detach();
    vk.destroy();
    ensure(vk.validationErrors==0 && vk.validationWarnings==0,"Vulkan validation reported a problem");
    std::cout<<"xr_frames=11 rendered="<<rendered<<" empty="<<empty<<" layer_pixels_checked="<<rendered*2
             <<" restart=1 origin_changes=1 tracking_revision="<<host.trackingRevision()
             <<" format="<<(unorm?"UNORM":"sRGB")<<" api="<<(compatibility?"1.3-compat":"1.4")
             <<" validation_errors=0 warnings=0\n";
}
void runControllers(bool noHaptics) {
    using Side=ControllerSide;
    using Status=HapticResult;
    constexpr auto left=Side::Left,right=Side::Right;
    Device vk;
    XrHost host;
    ensure(host.pulse(right,.25f,.020f)==Status::Unavailable,"haptic request before attachment");
    host.init();
    vk.init(studio::host::bootstrap({},&host),true,UINT32_MAX,14);
    host.attach(vk);
    host.setOrigin({0,1.52f,1.2f});
    unsigned submitted=0,presses=0,releases=0,cancelled=0;
    std::array<ControllerSample,2> previous{};
    std::array<ControllerState,2> replay{ControllerState(left),ControllerState(right)};
    {
        Pipeline pipeline(vk);
        pipeline.create(host.format());
        StereoView view;
        auto feedback=[&](Side side,float amplitude,float seconds,float frequency=0.f) {
            auto result=host.pulse(side,amplitude,seconds,frequency);
            ensure(result==(noHaptics?Status::Unavailable:Status::Submitted),"haptic availability or timing");
            submitted+=result==Status::Submitted;
        };
        for(int i=1;i<=24;++i) {
            ensure(host.begin(view) && host.running(),"controller scenario needs a drawable frame");
            const auto l=host.controller(left),r=host.controller(right);
            const auto predicted=host.predictedTimeNs();
            ensure(l.side==left && r.side==right && l.source!=r.source,"wrong subaction identity");
            ensure(l.syncSeconds==r.syncSeconds && (i==11?l.syncSeconds==0.:l.syncSeconds>0.),"sync clock not paired");
            ensure(l.grip==(i==3 || i==7 || i==8 || i==10 || (i>=13 && i<=15) || i==18 || i==21 || i==24),
                   "left control state");
            ensure(r.grip==((i>=2 && i<=4) || i==6 || i==10 || (i>=14 && i<=16) || i==20 || i==24),
                   "right control state");
            ensure(l.tracked==(i!=4 && i!=11 && i!=19) && r.tracked==(i!=7 && i!=11 && i!=21),
                   "tracked state or independent hand loss");
            ensure(l.poseValid==(i!=11 && i!=19) && r.poseValid==(i!=11 && i!=21),"invalid vs inferred grip pose");
            ensure(l.gripActive==(i!=11 && i!=22) && r.gripActive==(i!=11 && i!=17),"unavailable grab action");
            if(l.poseValid)
                ensure(near(l.position.x,-.25f) && near(l.position.y,1.12f) && near(l.position.z,.70f) &&
                       near(l.orientation.w,.70710678f) && near(l.orientation.y,-.70710678f),"left pose transform");
            if(r.poseValid)
                ensure(near(r.position.x,.25f) && near(r.position.y,1.02f) && near(r.position.z,.60f) &&
                       near(r.orientation.w,.70710678f) && near(r.orientation.y,.70710678f),"right pose transform");
            bool grip=false;
            glm::vec3 pos{};
            glm::quat rot{};
            ensure(host.input(pos,rot,grip)==r.tracked && grip==r.grip,"legacy API changed right hand");
            ensure(host.controller(right).sequence==r.sequence,"rereading a snapshot consumed input");
            if(i==4) {
                ensure(!r.gripChanged && r.gripChangeNs==previous[1].gripChangeNs,"unchanged value received a new timestamp");
                ensure(l.released && !l.tracked && l.gripActive && l.gripValue>.8f,"lost hand did not release");
                ensure(l.revision>previous[0].revision && r.revision==previous[1].revision,"right hand reset by left loss");
            }
            if(i==7) ensure(r.released && r.gripValue>.9f && !r.armed,"right orientation loss");
            if(i==8 || i==12 || i==18 || i==22) ensure(!r.armed && r.gripValue>.7f,"right recaptured on recovery");
            if(i==16) ensure(l.source!=previous[0].source && l.released && !l.armed &&
                             r.source==previous[1].source && r.grip,"profile change must affect only its hand");
            unsigned j=0;
            for(const auto& hand:{l,r}) {
                const auto& prev=previous[j];
                ensure(hand.sequence==unsigned(i) && hand.predictedDisplayNs==predicted && hand.focused==(i!=11),
                       "observation time/sequence");
                if(hand.gripChanged) ensure(hand.gripChangeNs==predicted-21'000'000-1'000*j,"wrong physical change time");
                if(!hand.gripActive) ensure(!hand.gripChangeNs && !hand.gripChanged,"inactive action retained a timestamp");
                ensure(hand.pressed==(hand.grip && !prev.grip) && hand.released==(!hand.grip && prev.grip),
                       "duplicate or missing grip transition");
                ensure(hand.cancelled==(hand.released && i!=5 && i!=9),"forced release mistaken for voluntary release");
                cancelled+=hand.cancelled;
                const auto restored=replay[j].update(hand);
                ensure(restored.grip==hand.grip && restored.pressed==hand.pressed && restored.released==hand.released &&
                       restored.revision==hand.revision && restored.sequence==hand.sequence && restored.cancelled==hand.cancelled &&
                       restored.gripChangeNs==hand.gripChangeNs,"replaying the same reading changed semantics");
                presses+=hand.pressed;
                releases+=hand.released;
                previous[j++]=hand;
            }
            if(i==1) {
                ensure(host.pulse(right,1.1f,.02f)==Status::Invalid && host.pulse(left,.2f,.09f)==Status::Invalid &&
                       host.pulse(left,.2f,.02f,321)==Status::Invalid && host.pulse(right,.2f,.00001f)==Status::Invalid &&
                       host.pulse(right,std::numeric_limits<float>::quiet_NaN(),.01f)==Status::Invalid &&
                       host.pulse(Side(9),.25f,.02f)==Status::Invalid,"invalid haptic request");
            } else if(i==2) {
                feedback(right,.25f,.020f);
                if(!noHaptics) ensure(host.pulse(right,.2f,.01f)==Status::Limited,"same-frame haptic burst");
            } else if(i==3) {
                feedback(left,.35f,.020f,120);
                if(!noHaptics) {
                    ensure(host.stopPulse(right)==Status::Stopped,"cannot stop right feedback");
                    ensure(host.pulse(right,.2f,.01f)==Status::Limited,"stop bypassed pulse spacing");
                }
            } else if(i==4) {
                ensure(host.pulse(left,.25f,.02f)==Status::Untracked,"haptic output on an inferred hand");
            } else if(i==6) {
                feedback(right,.2f,.015f);
            } else if(i==7) {
                ensure(host.pulse(left,.2f,.01f)==Status::Unavailable,"unbound action reported delivered feedback");
            } else if(i==10) {
                feedback(left,.2f,.010f);
                feedback(right,.4f,.010f);
            } else if(i==11) {
                ensure(host.pulse(right,.2f,.01f)==Status::Unfocused,"unfocused haptic output");
            } else if(i==13) {
                const auto status=host.pulse(left,.2f,.01f);
                ensure(status==(noHaptics?Status::Unavailable:Status::Unfocused),"focus race at haptic submission");
            } else if(i==14) {
                feedback(right,.2f,.02f);
            } else if(i==18) {
                feedback(left,.2f,.02f);
            } else if(i==20) {
                feedback(right,.15f,.02f);
            } else if(i==24) {
                feedback(left,1.f,.080f,320.f);
                feedback(right,.15f,.02f);
            }
            pipeline.draw(host.output());
            host.end(true);
        }
        if(!noHaptics) {
            constexpr auto iterations=500'000;
            std::uint64_t checksum{};
            const auto started=std::chrono::steady_clock::now();
            for(int k=0;k<iterations;++k) {
                const auto l=host.controller(left),r=host.controller(right);
                checksum+=l.sequence+3*r.revision+std::uint64_t(l.gripChangeNs-r.gripChangeNs);
            }
            const auto elapsed=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-started).count();
            ensure(checksum && host.controller(left).sequence==24,"polling observations changed tracker state");
            std::cout<<"controller_read_pairs="<<iterations<<" mean_ns_per_pair="<<elapsed/iterations
                     <<" checksum="<<checksum<<"\n";
        }
        const auto a=host.controller(left);
        constexpr glm::vec3 anchor{.2f,1.6f,.8f};
        const auto angle=glm::radians(30.f);
        const auto yaw=glm::angleAxis(angle,glm::vec3(0,1,0));
        host.setOrigin(anchor,angle);
        const auto b=host.controller(left);
        ensure(b.released && b.cancelled && !b.tracked && b.revision>a.revision && host.controller(right).cancelled,
               "origin change retained input");
        releases+=2;
        cancelled+=2;
        ensure(host.begin(view),"missing reanchored frame");
        const auto moved=host.controller(right);
        ensure(moved.tracked && moved.armed && !moved.grip && !host.controller(left).armed,"reanchor arming");
        ensure(glm::length(moved.position-(anchor+yaw*glm::vec3(.25f,-.5f,-.6f)))<1.e-5f,
               "reanchored grip position");
        ensure(glm::length(moved.orientation*glm::vec3(0,0,-1)-yaw*glm::vec3(-1,0,0))<1.e-5f,
               "reanchored grip rotation");
        pipeline.draw(host.output());
        host.end(true);
        ensure(host.begin(view),"missing frame after event loss");
        const auto afterGap=host.controller(right);
        ensure(afterGap.source!=moved.source && afterGap.revision>moved.revision && afterGap.tracked &&
               afterGap.gripValue>.8f && !afterGap.grip && !afterGap.armed,"event gap silently reacquired an object");
        pipeline.draw(host.output());
        host.end(true);
    }
    host.detach();
    ensure(host.pulse(left,.2f,.01f)==Status::Unavailable,"feedback after detach");
    vk.destroy();
    ensure(!vk.validationErrors && !vk.validationWarnings,"controller test Vulkan validation failed");
    ensure(presses==13 && presses==releases && cancelled==11 && submitted==(noHaptics?0u:10u),"missing press, release or haptic event");
    std::cout<<"controller_samples=52 presses="<<presses<<" releases="<<releases<<" cancelled="<<cancelled<<" submitted="<<submitted
             <<" bound_outputs="<<(!noHaptics)<<" validation_errors=0 warnings=0\n";
}
} // namespace

int main(int argc,char** argv) {
    try {
        ensure(argc==2 && std::getenv("XR_RUNTIME_JSON"),"run this test through CTest with an isolated runtime");
        mathChecks();
        if(std::string(argv[1])=="unavailable") {
            try {
                XrHost host;
                host.init();
            } catch(const std::runtime_error& e) {
                ensure(std::string(e.what()).find("desktop mode")!=std::string::npos,"missing runtime diagnostic unavailable");
                std::cout<<"no_runtime="<<e.what()<<"\n";
                return 0;
            }
            throw std::runtime_error("missing runtime should fail");
        }
        if(std::string(argv[1])=="reject13") {
            XrHost host;
            host.init();
            VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
            app.apiVersion=VK_API_VERSION_1_3;
            VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
            ci.pApplicationInfo=&app;
            VkInstance instance{};
            try {
                host.createVkInstance(ci,instance);
            } catch(const std::runtime_error& e) {
                ensure(std::string(e.what()).find("below the OpenXR runtime minimum")!=std::string::npos &&
                       !instance,"expected an explicit API minimum diagnostic before instance creation");
                std::cout<<"expected_api_rejection="<<e.what()<<"\n";
                return 0;
            }
            if(instance) vkDestroyInstance(instance,nullptr);
            throw std::runtime_error("Vulkan 1.3 should fail on a runtime requiring 1.4");
        }
        if(std::string(argv[1])=="controllers" || std::string(argv[1])=="no_haptics") {
            runControllers(std::string(argv[1])=="no_haptics");
            return 0;
        }
        run(std::string(argv[1])=="unorm",std::string(argv[1])=="compat13");
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"XR regression failed: "<<e.what()<<"\n";
        return 1;
    }
}
