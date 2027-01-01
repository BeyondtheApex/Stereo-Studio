#pragma once
#include "Program.hpp"
#include "core/Path.hpp"
#include "FrameCost.hpp"
#include "Player.hpp"
#include "Startup.hpp"
#include "LaunchValue.hpp"
#include "control/Protocol.hpp"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <span>
#include <map>
#include <vector>
#include <cwchar>
#include <optional>
#include <sstream>
#include <string>
#include <algorithm>
#include <fstream>
#include <format>

namespace studio {
using Clock=std::chrono::steady_clock;
inline double millis(Clock::time_point start,Clock::time_point end=Clock::now()){
    return std::chrono::duration<double,std::milli>(end-start).count();
}
inline fs::path leftRight(const fs::path& root,uint64_t frame){
    char name[48];std::snprintf(name,sizeof(name),"f%06llu.png",(unsigned long long)frame);
    return root/name;
}
struct LaunchRequest {
    startup::Overrides overrides;
    std::string sceneOption,renderOption;
    bool frameLimit{},explicitWindow{};
};
struct Options : contract::ClockValues {
    fs::path app,ir,avatar,framesDir,photos,still,desktopShot,metrics,spv,sceneDump,probes,actorLog,palmAudit,limbAudit,meshAudit,solidAudit,stageAudit,fingerAudit,digitAudit,events,inputLog,jointLog,bodyLog;
    fs::path viewLog,readback,commandLog,commandReplay,bindings;
    bool commands()const noexcept{return !commandLog.empty()||!commandReplay.empty();}
    uint32_t gpu=UINT32_MAX,budgetUs=UINT32_MAX;
    const wire::LaunchEvents* eventSources{};
    int workers=-1;
    int api=contract::launchDefault::deviceApi,view=0,style=0;
    uint32_t frames=0,warmup=contract::launchDefault::playbackWarmup,photoWarmup=contract::launchDefault::capturePhotoWarmup;
    uint32_t sampleEvery=contract::launchDefault::captureEvery,photoEvery=0,shadow=contract::launchDefault::sceneShadow,samples=0;
    double photoHz=0;
    VkExtent2D extent{contract::launchDefault::sceneSizeWidth,contract::launchDefault::sceneSizeHeight},
               window{contract::launchDefault::deviceWindowWidth,contract::launchDefault::deviceWindowHeight};
    bool headless=false,validate=false,debug=false,exact=false,pad=false,fluid=false,paused=false;
    bool cpu=false,depth=false,noCapture=false,watch=false,xr=false,novsync=false,profile=false;
    wire::SimulationMode simulation=contract::defaultSimulation;
    bool pipelineSimulation=false,interpolatePhysics=false;
    bool parallel=false,prewarm=false,prewarmFrames=false,hostState=false;
    bool foregroundAssets=false; // diagnostic control for the CPU candidate stage
    bool loop=false,prepareLoop=false,hold=false,forceReset=false,drawProxy=false,exitAtEnd=false;
    double ipd=-1;
    uint64_t slowDisk=0;
    std::string styleName,ipc;
    static void help(std::ostream& out=std::cout){
        out<<R"doc(Stereo Studio | C++23 / Vulkan / TypeScript authoring
  studio [--program FILE.ir.json] [options]
  Compute requires headless execution. Scenes and renderer plans can use a window or XR.
  Project launch settings and native options share the same fields.
)doc";
        using Scope=contract::LaunchScope;
        using Kind=contract::LaunchKind;
        auto section=[&](Scope scope,std::string_view title){
            out<<'\n'<<title<<'\n';
            for(auto& option:contract::launchFields){
                if(option.scope!=scope)continue;
                out<<"  "<<option.flag;
                if(!option.choices.empty())out<<' '<<option.choices.substr(1,option.choices.size()-2);
                else if(option.kind==Kind::Count||option.kind==Kind::Number)
                    out<<" ["<<std::format("{}",option.low)<<".."<<std::format("{}",option.high)<<"]";
                else if(option.kind==Kind::Extent)out<<" WIDTHxHEIGHT";
                else if(option.kind==Kind::Text)out<<" TEXT";
                out<<"   "<<option.name;
                if(!option.fallback.empty())out<<" (default "<<option.fallback<<')';
                out<<'\n';
            }
        };
        section(Scope::All,"All programs");
        section(Scope::Display,"Scenes and renderer plans");
        section(Scope::Gpu,"Compute and renderer exports");
        section(Scope::Renderer,"Renderer input bindings and progressive budget per pulse, microseconds");
        section(Scope::Scene,"Scene playback and diagnostics");
        out<<R"doc(
  Clock rates use Hz. Positions in time use seconds. IPD is in metres.
  Shadow and image dimensions are in pixels. Capture disk limits use MiB/s.
  Readbacks export the last submitted version of each requested output.
  Disabling photography keeps single shots and stereo image sequences.
  Camera input, mesh, solid, finger and stage audits use separate diagnostic files.
  Indexed control recording uses a local IPC channel. Replay runs without live IPC.
)doc";
    }
    [[nodiscard]] LaunchRequest parse(int argc,char** argv,std::span<const Argument> tags={},
                                      const wire::HostSurfaces* surfaces=nullptr){
        LaunchRequest request;
        ensure(tags.empty()||tags.size()==size_t(argc),"Incomplete argument provenance");
        app=fs::weakly_canonical(fs::absolute(utf8Path(argv[0]))).parent_path();
        ir=app/"authoring/studio.ir.json";spv=app/"spv";
        if(surfaces){
            headless=surfaces->windows.empty();
            xr=surfaces->projectionTarget.has_value();
        }
        bool explicitSize=false;
        std::string photoOption;
        for(int i=1;i<argc;++i){
            std::string arg=argv[i];
            if(!tags.empty()&&tags[i]==Argument::Value)
                throw std::runtime_error("Unexpected value after "+std::string(argv[i-1]));
            auto take=[&](){
                if(++i==argc||(!tags.empty()&&tags[i]!=Argument::Value))
                    throw std::runtime_error("Missing value for "+arg);
                return std::string(argv[i]);
            };
            if(arg=="--help"||arg=="-h"){help();std::exit(0);}
            if(arg=="--program"){ir=fs::absolute(utf8Path(take()));continue;}
            const auto* field=contract::launchField(arg);
            ensure(field,"Unknown option "+arg);
            using Key=contract::LaunchKey;
            using Scope=contract::LaunchScope;
            if(surfaces&&(field->key==Key::DeviceWindow||field->key==Key::DeviceXr||
                          field->key==Key::DeviceHeadless||field->key==Key::DeviceNoVsync))
                throw std::runtime_error(arg+" conflicts with project.surfaces");
            // An explicit default is still a request in its declared domain.
            if(field->scope==Scope::Scene&&request.sceneOption.empty())request.sceneOption=arg;
            if(field->scope==Scope::Display&&request.renderOption.empty())request.renderOption=arg;
            auto number=[&](){return startup::number(*field,take());};
            auto count=[&](){return uint32_t(number());};
            auto text=[&](){
                auto value=take();
                startup::checkValue(*field,value);
                return value;
            };
            auto path=[&](){return fs::absolute(utf8Path(text()));};
            auto dimensions=[&](){
                auto [w,h]=startup::extent(take());
                return VkExtent2D{w,h};};
            auto choice=[&](std::span<const std::string_view> names){
                auto value=text();auto it=std::find(names.begin(),names.end(),value);
                ensure(it!=names.end(),"Unrecognized value for "+arg);return int(it-names.begin());};
            switch(field->key){
            case Key::DeviceAdapter:gpu=count();break;
            case Key::DeviceApi:api=int(count());break;
            case Key::DeviceValidate:validate=true;break;
            case Key::DeviceHeadless:headless=true;break;
            case Key::DeviceWindow:window=dimensions();request.explicitWindow=true;break;
            case Key::DeviceXr:xr=true;break;
            case Key::DeviceNoVsync:novsync=true;break;
            case Key::TasksWorkers:workers=int(count());break;
            case Key::TasksParallelFrame:parallel=true;break;
            case Key::TasksPipelineSimulation:pipelineSimulation=true;break;
            case Key::TasksPrewarm:prewarm=true;break;
            case Key::TasksPrewarmFrames:prewarmFrames=true;break;
            case Key::TasksForegroundAssets:foregroundAssets=true;break;
            case Key::TasksBudgetUs:budgetUs=count();break;
            case Key::ClockPhysicsHz:case Key::ClockDisplayHz:
            case Key::ClockStartSeconds:case Key::ClockEndSeconds:
                ensure(request.overrides.parseClock(arg,[&](double,double){return number();},
                       !tags.empty()&&tags[i]==Argument::Project),"Invalid clock mapping");
                break;
            case Key::PlaybackPreset:
                ensure(!request.overrides.preset,"Only one --preset may be selected");
                request.overrides.preset=text();
                break;
            case Key::PlaybackFrames:frames=count();request.frameLimit=true;break;
            case Key::PlaybackWarmup:warmup=count();break;
            case Key::PlaybackLoop:loop=true;break;
            case Key::PlaybackLoopOff:hold=true;break;
            case Key::PlaybackPrepareLoop:prepareLoop=true;break;
            case Key::PlaybackPaused:paused=true;break;
            case Key::PlaybackWatch:watch=true;break;
            case Key::SceneAvatar:avatar=path();break;
            case Key::SceneShaders:spv=path();break;
            case Key::SceneSize:extent=dimensions();explicitSize=true;break;
            case Key::SceneShadow:shadow=count();break;
            case Key::SceneSamples:samples=count();break;
            case Key::SceneIpd:ipd=number();break;
            case Key::SceneView:view=choice(wire::RuntimeViewNames);break;
            case Key::SceneStyle:style=choice(wire::RuntimeStyleNames);break;
            case Key::SceneHostState:hostState=true;break;
            case Key::SceneInterpolatePhysics:interpolatePhysics=true;break;
            case Key::SceneCpu:cpu=true;break;
            case Key::ScenePad:pad=true;break;
            case Key::SceneFluid:fluid=true;break;
            case Key::SceneProxy:drawProxy=true;break;
            case Key::CaptureDisabled:noCapture=true;break;
            case Key::CaptureFolder:photoOption=arg;photos=path();break;
            case Key::CapturePhotoEvery:photoOption=arg;photoEvery=count();break;
            case Key::CapturePhotoHz:photoOption=arg;photoHz=number();break;
            case Key::CapturePhotoWarmup:photoOption=arg;photoWarmup=count();break;
            case Key::CaptureDiskMiBPerSecond:photoOption=arg;slowDisk=uint64_t(number()*1048576.);break;
            case Key::CaptureExact:exact=true;break;
            case Key::CaptureDepth:photoOption=arg;depth=true;break;
            case Key::CaptureEvery:sampleEvery=count();break;
            case Key::CaptureSequence:framesDir=path();break;
            case Key::CaptureShot:still=path();break;
            case Key::CaptureDesktopShot:desktopShot=path();break;
            case Key::CaptureReadback:readback=path();break;
            case Key::DiagnosticsProfile:profile=true;break;
            case Key::DiagnosticsMetrics:metrics=path();break;
            case Key::DiagnosticsSaveProgram:sceneDump=path();break;
            case Key::DiagnosticsEvents:events=path();break;
            case Key::DiagnosticsInputLog:inputLog=path();break;
            case Key::DiagnosticsViews:viewLog=path();break;
            case Key::DiagnosticsProbes:probes=path();break;
            case Key::DiagnosticsActors:actorLog=path();break;
            case Key::DiagnosticsPalmAudit:palmAudit=path();break;
            case Key::DiagnosticsLimbAudit:limbAudit=path();break;
            case Key::DiagnosticsMeshAudit:meshAudit=path();break;
            case Key::DiagnosticsSolidAudit:solidAudit=path();break;
            case Key::DiagnosticsStageAudit:stageAudit=path();break;
            case Key::DiagnosticsFingerAudit:fingerAudit=path();break;
            case Key::DiagnosticsDigitAudit:digitAudit=path();break;
            case Key::DiagnosticsJoints:jointLog=path();break;
            case Key::DiagnosticsBodies:bodyLog=path();break;
            case Key::InputBindings:
                ensure(bindings.empty(),"Repeated --bindings");
                bindings=path();
                break;
            case Key::InputIpc:
                ensure(ipc.empty(),"Repeated --ipc");
                ipc=text();
                break;
            case Key::InputCommandLog:case Key::InputCommandReplay:
                ensure(!commands(),"Choose one command tape");
                (field->key==Key::InputCommandLog?commandLog:commandReplay)=path();
                break;
            }
        }
        ensure(!loop||!hold,"--loop conflicts with --no-loop");
        if(headless&&!frames&&!xr)frames=1;
        if(!headless&&!hold)loop=true;
        ensure(!interpolatePhysics||!exact,
               "--interpolate-physics requires a non-exact display clock");
        ensure(!pipelineSimulation||(headless&&!xr&&!watch),
               "--pipeline-simulation requires deterministic --headless playback");
        ensure(!prepareLoop||loop,"--prepare-loop requires looping playback");
        if(xr&&!explicitSize)extent={0,0};
        ensure(!noCapture||photoOption.empty(),"--no-capture conflicts with "+photoOption);
        ensure(!exact||(!xr&&headless),"Exact recording requires offline --headless without XR");
        ensure(!cpu||(!fluid&&!pad),"FEM and PBD require Vulkan Direct physics");
        ensure(!headless||desktopShot.empty(),"Desktop screen grab requires a window");
        ensure(!surfaces||desktopShot.empty()||
               (surfaces->windows.size()==1&&!surfaces->windows.front().optional),
               "Desktop screen grab requires one required window");
        ensure(!photoHz||(!photoEvery&&!photos.empty()),"--photo-hz needs --capture and is exclusive with --photo-every");
        ensure(!photoWarmup||(!exact&&!photos.empty()&&!photoEvery),"--photo-warmup needs realtime periodic capture");
        ensure(!photoEvery||!photos.empty(),"--photo-every requires a capture folder");
        if(commands()){
            ensure(headless&&!xr&&!exact&&!watch&&!pipelineSimulation,
                   "Command tapes require indexed --headless playback without XR, exact shutter, watch or forecast");
            ensure(commandReplay.empty()!=ipc.empty(),
                   "Record with --ipc and replay without a live endpoint");
        }
        checkDiagnosticPaths();
        return request;
    }
    bool samplesLiveInput()const noexcept{
        return !headless||xr||!commandReplay.empty()||(!ipc.empty()&&!exact&&!pipelineSimulation);
    }
    bool realtimeClock()const noexcept{
        return simulation==wire::SimulationMode::Realtime||
               (simulation==wire::SimulationMode::Auto&&(!headless||xr));
    }
    fs::path stepMetrics()const{
        auto path=metrics;
        path+=".steps.csv";
        return path;
    }
    fs::path deviceMetrics()const{auto path=metrics;return path+=".device.csv";}
    fs::path calibrationMetrics()const{auto path=metrics;return path+=".calibration.csv";}
    fs::path deliveryMetrics()const{auto path=metrics;return path+=".outputs.csv";}
    void checkDiagnosticPaths(const fs::path& steps={})const{
        // Reject aliases before opening either stream. Two diagnostics can
        // otherwise truncate or interleave one another and appear to succeed.
        std::vector<fs::path> files;
        for(const auto* file:{&metrics,&probes,&actorLog,&palmAudit,&limbAudit,&meshAudit,&solidAudit,&stageAudit,
                              &fingerAudit,&digitAudit,&events,&inputLog,&commandLog,&commandReplay,&jointLog,&bodyLog,&viewLog}){
            if(!file->empty())files.push_back(fs::weakly_canonical(*file));
        }
        if(!steps.empty()){
            files.push_back(fs::weakly_canonical(steps));
            files.push_back(fs::weakly_canonical(deviceMetrics()));
            files.push_back(fs::weakly_canonical(calibrationMetrics()));
        }
        if(profile&&!metrics.empty()&&!noCapture)files.push_back(fs::weakly_canonical(deliveryMetrics()));
        const size_t outputs=files.size();
        if(outputs)for(const auto* other:{&ir,&avatar,&sceneDump,&still,&desktopShot,&bindings})
            if(!other->empty())files.push_back(fs::weakly_canonical(*other));
        for(size_t i=0;i<outputs;++i)for(size_t j=i+1;j<files.size();++j){
            const auto& a=files[i];
            const auto& b=files[j];
            std::error_code ec;
            bool same=a==b||fs::equivalent(a,b,ec);
#ifdef _WIN32
            if(!same)same=_wcsicmp(a.c_str(),b.c_str())==0;
#endif
            ensure(!same,"Diagnostic paths must be distinct: "+pathText(a));
        }
    }
};
struct Measure {
    FrameCost* costs{};
    double inputEventMs=-1;
    uint32_t simSteps{},leftOwner{},actorCount{},exposureTaps{},exposureWrites{};
    glm::vec3 leftPalm{};
    float leftGrip{};
    uint64_t frame=0,tick=0,version=0;
    double ms=0,wait=0,physics=0,motion=0,record=0,loopResetMs=0;
    float time=0;
    glm::vec3 target{},hand{},palm{},prop{};
    int grip=0,grab=0,contact=0,valid=0;
    uint32_t hostSamples{},advanceOnly{},deviceOnly{},targetReads{},targetBytes{};
    bool contactSampled{},handEnabled{},propEnabled{};
    uint64_t presentation{};
    double inputSeconds{},animationSeconds{},simulationSeconds{},displaySeconds{},sampleSeconds{},prepareMs{},jobsMs{},poseWallMs{},inputAgeMs{};
    int64_t predictedNs{};
    uint32_t owner{},bodyId=UINT32_MAX;
    bool presented=true,photo=false;
    glm::vec3 balance{},tilt{},stepFoot{};
    float balanceMargin{},stepPhase{};
};
} // namespace studio
