#define SDL_MAIN_HANDLED
#include "../Window.hpp"
#include "host/Outputs.hpp"
#include "host/Targets.hpp"
#include "renderer/Table.hpp"
#include "xr/XrHost.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <fstream>

namespace {
using namespace studio;
using namespace studio::render;
template<class F>void reject(F&& f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Expected output binding rejection");
}
void run(Device& d,gpu::test::Window& desktop,Present& main,Present& aux,XrHost& xr,
         const Session::Prepared& program){
    std::array routes{
        host::Target{"desktop","image",host::windowOutput(main,"visible")},
        host::Target{"auxiliary","image",host::windowOutput(aux,"optional",Present::Wait::Optional)},
        host::Target{"projection","image",host::projectionOutput(xr,"hmd")}
    };
    auto duplicate=routes;
    duplicate[0].adapter=routes[1].adapter;
    reject([&]{host::Targets bad(d,duplicate);});
    std::array wrong{BindingTarget{"camera",{0,VK_FORMAT_R8G8B8A8_UNORM,{160,96}}}};
    reject([&]{program.targets(wrong);});
    host::Targets targets(d,routes);
    Session session(d,targets.bind(program));
    targets.installed(session);
    auto camera=session.unit("camera");
    const bool filtered=session.plan(camera).description().outputs.size()>2;
    Table table(d,session.plan(camera),"observations",16);
    table.reserve(2);
    std::ofstream reference("expected.rgba",std::ios::binary|std::ios::trunc);
    ensure(bool(reference),"Expected XR reference file");
    uint32_t presentations=0,spares=0,changes=0;
    int quantization=0;
    int64_t predicted=0;
    for(uint32_t f=1;f<=9;++f){
        if(f==3||f==7){
            auto e=desktop.resize(f==3?223:320,f==3?137:180);
            main.changed(int(e.width),int(e.height));
        }
        if(f==2)aux.changed(1,1);
        if(f==3)aux.changed(0,0);
        if(f==5)aux.changed(1,1);
        if(f==8)main.invalidateSurface();
        ensure(targets.probe(),"Required output unavailable");
        if(targets.needsBinding()){
            session.replace(targets.bind(program));
            targets.installed(session);
            reject([&]{session.plan(camera);});
            camera=session.unit("camera");
            ++changes;
        }
        StereoView eyes;
        ensure(xr.begin(eyes)&&xr.predictedTimeNs()>predicted,"Missing XR prediction");
        predicted=xr.predictedTimeNs();
        const uint32_t page=f%Frames;
        Sample stamp{1,1,f,double(f)/90,predicted};
        if(f==4){
            auto bad=stamp;--bad.predictedNs;
            reject([&]{targets.acquire(page,bad);});
            xr.end(false);
            continue;
        }
        ensure(targets.acquire(page,stamp),"Acquisition failure");
        const auto* p=targets.projections();
        ensure(p&&p->vp.size()==2&&p->predictedTimeNs==predicted,"Projection sample mismatch");
        std::array<glm::vec4,3> observation{};
        for(uint32_t i=0;i<2;++i)
            observation[1-i]={p->eyes[i].x,p->eyes[i].y,p->vp[i][0][0],float(f)/20};
        observation[2]=(observation[0]+observation[1])*.5f;
        auto data=table.write({1,f},std::as_bytes(std::span(observation))).value();
        std::array values{HostValue{session.source("camera/observations"),data.records}};
        Pulse pulse{stamp,values};
        pulse.destinations=targets.presentations();
        if(f==1){
            auto input=pulse.destinations[0];
            std::array bad{input,input};
            auto broken=pulse;broken.destinations=bad;
            auto before=d.latest();
            reject([&]{session.advance(broken);});
            ensure(!bad[0].accepted&&d.latest()==before,"Bad acquisition reached the GPU");
        }
        if(f==6||f==9){
            const auto owner=session.installation();
            const auto before=d.latest();
            auto inputs=values;
            auto trial=pulse;
            host::Targets::Rebind staged(targets);
            auto install=[&]{
                return session.stage(targets.bind(program),[&](const Connections& keys){
                    inputs.front().source=keys.source("camera/observations");
                    trial.sources=inputs;
                    trial.destinations=staged.review(keys);
                    if(f==6)trial.destinations.front().unit.owner=owner;
                    return trial;
                });
            };
            if(f==6){
                reject(install);
                ensure(session.installation()==owner&&!pulse.destinations.front().accepted&&
                       pulse.destinations.front().unit.owner==owner,"Failed review consumed an acquired image");
            }else{
                ensure(install()&&session.installation()!=owner,"Staged output routes were not installed");
                staged.apply();
                reject([&]{session.plan(camera);});
                camera=session.unit("camera");
                pulse.destinations=targets.presentations();
                values.front().source=inputs.front().source;
                ensure(pulse.destinations.data()==trial.destinations.data()&&
                       pulse.destinations.front().unit.owner==session.installation(),"Lost staged presentation");
            }
            ensure(d.latest()==before,"Review advanced the output timeline");
        }
        if(filtered&&f==6)session.resetHistory(camera,"temporal","B");
        auto decisions=session.advance(pulse);
        for(auto& result:pulse.destinations){
            ensure(result.accepted&&session.decision(result.unit).receipt->point==result.accepted->point,
                "Missing submission handoff");
            auto& input=decisions[result.unit.index].inputs[0];
            ensure(input.sequence==f,"Wrong input version");
            if(targets.optional(result.unit))++spares;
        }
        auto& optional=session.decision(session.unit("auxiliary"));
        if(f==1)ensure(optional.state==Delivery::Paused,"Unconfigured target submitted");
        if(f==3)ensure(optional.state==Delivery::Missing,"Suspended optional target submitted");
        targets.finish();
        xr.end(true);
        STUDIO_VK(d.wait(d.submittedPoint(),5'000'000'000ull));
        session.poll();
        ++presentations;
        // Compare the normalized rasterizer against the CPU independently.
        // The actual producer bytes are the strict display transport reference.
        auto read=[&](const char* name){
            return session.read(camera,*session.decision(camera).receipt,session.plan(camera).output(name)).value();
        };
        auto source=read("reference");
        auto raw=filtered?read("raw"):source;
        constexpr size_t layerBytes=160*96*4;
        ensure(source.size()==3*layerBytes&&raw.size()==source.size(),"Missing camera layers");
        auto byte=[](float x){return uint8_t(std::lround(std::clamp(x,0.f,1.f)*255));};
        for(uint32_t i=0;i<3;++i){
            auto v=observation[i];
            std::array<uint8_t,4> color{byte(.5f+v.x),byte(.5f+.1f*v.y),byte(v.z*.25f+v.w),255};
            auto plane=raw.subspan(layerBytes*i,layerBytes);
            if(filtered){
                const auto ordinal=i==1&&f>=6?presentations-4:presentations;
                const uint32_t key=11+64*i;
                const uint32_t expected[]{160*96,key*ordinal,ordinal,key};
                const char* counters[]{"a","b","c"};
                auto result=read(counters[i]);
                ensure(result.size()==sizeof(expected)&&!std::memcmp(result.data(),expected,sizeof(expected)),
                       "Presentation advanced or reset the wrong view");
                const uint32_t shift[]{key,7,ordinal,0};
                const auto output=source.subspan(layerBytes*i,layerBytes);
                for(size_t p=0;p<plane.size();++p)
                    ensure(uint8_t(output[p])==uint8_t(uint8_t(plane[p])+shift[p%4]),"Filtered projection pixel");
            }
            for(size_t p=0;p<plane.size();++p){
                int error=std::abs(int(plane[p])-color[p%4]);
                ensure(error<=int(p%4!=3),"Camera observation outside UNORM precision");
                quantization=std::max(quantization,error);
            }
        }
        for(auto layer:{1,0})
            reference.write(reinterpret_cast<const char*>(source.data()+layer*layerBytes),layerBytes);
    }
    reference.close();
    ensure(reference&&main.presentations==presentations&&aux.presentations==spares&&spares&&changes==3,
           "Unexpected swapchain counts");
    ensure(session.costs(camera).accepted==8&&session.costs(camera).executor.pipelineBuilds==1&&
        session.costs(session.unit("desktop")).executor.pipelineHits==1,"Resize lost compatible work");
    if(filtered){
        const auto c=session.costs(camera).executor.extensions;
        const bool queued=c.queueSubmissions!=0;
        ensure(c.instances==(queued?2:3)&&c.calls==8*c.instances&&c.dispatches==24&&c.resets==4&&
               c.hostPrefixes==(queued?8:0)&&c.queueSubmissions==(queued?16:0)&&c.gpuWaits==c.queueSubmissions,
               "Endpoint changes duplicated filter work");
        std::printf("filter views=3 samples=8 resets=%llu calls=%llu waits=%llu\n",c.resets,c.calls,c.gpuWaits);
    }
    ensure(table.costs().uploadedBytes==8*48,"Wrong pose upload size");
    std::printf("cpu-to-unorm maxCodeDifference=%d\n",quantization);
    std::printf("targets windows=2 rebind=%u projection=%u auxiliary=%u rejected-prediction=1 camera=%llu\n",
        changes,presentations,spares,session.costs(camera).accepted);
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==2&&std::getenv("STUDIO_TEST_XR_APP_HANDS"),"Require the private XR fixture");
    auto program=studio::render::Session::prepare(argv[1]);
    studio::gpu::test::Window screen,auxiliary(256,144);
    studio::Device device;
    studio::XrHost xr;
    xr.init();
    {
        studio::Present a(device,screen.window),b(device,auxiliary.window);
        device.init(studio::host::bootstrap({&a,&b},&xr),true,UINT32_MAX,14);
        xr.attach(device);
        a.vsync=b.vsync=false;
        studio::ensure(a.resize(),"Cannot initialize desktop");
        b.changed(0,0);
        run(device,screen,a,b,xr,program);
    }
    xr.detach();
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Display validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Displays: %s\n",e.what());return 1;
}
