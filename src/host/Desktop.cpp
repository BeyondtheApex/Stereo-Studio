#include "Desktop.hpp"
#include "Outputs.hpp"
#include "bridge/scene/SceneRenderer.hpp"
#include "core/Check.hpp"
#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>
#include <set>
#include <utility>

namespace studio::host {
void validateSurfaces(const wire::HostSurfaces& host,const wire::OutputPlan* plan){
    using wire::TargetKind;
    std::set<std::string_view> names;
    auto valid=[](const std::string& text){
        return !text.empty()&&text.find_first_of("\r\n\0",0,3)==text.npos;
    };
    auto bind=[&](const std::string& target,TargetKind kind){
        ensure(valid(target)&&names.insert(target).second,"Invalid or duplicate host target: "+target);
        ensure(plan&&std::ranges::count(plan->targets,target,&wire::OutputTarget::name)==1&&
               std::ranges::find(plan->targets,target,&wire::OutputTarget::name)->kind==kind,
               "No matching output target: "+target);
        ensure(std::ranges::find(plan->bindings,target,&wire::OutputBinding::target)!=plan->bindings.end(),
               "Unbound host target: "+target);
    };
    for(const auto& w:host.windows){
        ensure(!w.title||valid(*w.title),"Invalid window title");
        bind(w.target,TargetKind::Window);
    }
    if(host.projectionTarget)bind(*host.projectionTarget,TargetKind::XR);
    if(plan)for(const auto& target:plan->targets)
        if(target.kind==TargetKind::Window||target.kind==TargetKind::XR)
            ensure(names.contains(target.name),"Missing host target: "+target.name);
}

void Desktop::open(std::span<const wire::HostWindow> requests,bool visible){
    if(requests.empty())return;
    ensure(!initialized,"Desktop already open");
    if(!SDL_InitSubSystem(SDL_INIT_VIDEO))throw std::runtime_error(SDL_GetError());
    initialized=true;
    // SDL may consider every remaining hidden window inactive. The host
    // counts its own live endpoints, including any projection runtime.
    if(auto* old=SDL_GetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE))previousQuitHint=old;
    ensure(SDL_SetHintWithPriority(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE,"0",SDL_HINT_OVERRIDE),
           "Cannot select application-managed window closing");
    handles.reserve(requests.size());
    for(const auto& request:requests){
        const auto& title=request.title?*request.title:request.target;
        auto flags=SDL_WINDOW_VULKAN|SDL_WINDOW_RESIZABLE|SDL_WINDOW_HIGH_PIXEL_DENSITY;
        if(!visible||!request.visible)flags|=SDL_WINDOW_HIDDEN;
        auto* w=SDL_CreateWindow(title.c_str(),int(request.width),int(request.height),flags);
        if(!w)throw std::runtime_error(SDL_GetError());
        handles.push_back(w);
    }
}
void Desktop::close(size_t i)noexcept{
    if(auto* w=std::exchange(handles[i],nullptr))SDL_DestroyWindow(w);
}
Desktop::~Desktop(){
    for(size_t i=0;i<handles.size();++i)close(i);
    if(initialized){
        SDL_ResetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE);
        if(previousQuitHint)SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE,previousQuitHint->c_str());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
}

Displays::Displays(Desktop& parent,Device& gpu,std::span<const wire::HostWindow> config,bool trace)
        :desktop(parent),requests(config),report(trace){
    outputs.reserve(config.size());inputs.reserve(config.size());
    for(size_t i=0;i<config.size();++i){
        auto* window=desktop.at(i);
        const auto id=SDL_GetWindowID(window);
        if(!id)throw std::runtime_error(SDL_GetError());
        auto& display=outputs.emplace_back(std::make_unique<Present>(gpu,window));
        display->vsync=config[i].vsync;
        inputs.push_back({display.get(),id,config[i].optional,config[i].input});
    }
}
DeviceBootstrap Displays::bootstrap(XrHost* xr)const{
    std::vector<Present*> targets;
    targets.reserve(outputs.size());
    for(const auto& p:outputs)targets.push_back(p.get());
    return host::bootstrap(targets,xr);
}
void Displays::describe(uint32_t i,bool closing)const{
    if(!report)return;
    const auto& p=*outputs[i];
    const auto& req=requests[i];
    nlohmann::json data={{"index",i},{"target",req.target},{"id",inputs[i].id},
        {"requested",{req.width,req.height}},{"extent",{p.size.width,p.size.height}},
        {"format",int(p.format)},{"presentMode",int(p.negotiatedMode)},{"images",p.images.size()},
        {"optional",req.optional},{"input",req.input},{"vsync",req.vsync},
        {"hidden",bool(SDL_GetWindowFlags(p.window)&SDL_WINDOW_HIDDEN)},
        {"submitted",p.submissions},{"presented",p.presentations},{"chains",p.replacements}};
    std::cout<<(closing?"host_closed ":"host_window ")<<data.dump()<<std::endl;
}
void Displays::attach(SceneRenderer& renderer,XrHost* xr,std::string_view projectionName){
    std::vector<OutputAdapter> endpoints;
    endpoints.reserve(outputs.size()+bool(xr));
    for(uint32_t i=0;i<outputs.size();++i){
        auto& p=*outputs[i];
        ensure(p.resize(),"Window has no initial drawable surface: "+requests[i].target);
        auto mode=requests[i].optional?Present::Wait::Optional:Present::Wait::Required;
        endpoints.push_back(windowOutput(p,requests[i].target,mode));
        describe(i,false);
    }
    if(xr)endpoints.push_back(projectionOutput(*xr,projectionName));
    renderer.setOutputs(endpoints);
}
bool Displays::retire(SceneRenderer& renderer){
    bool more=false;
    for(uint32_t i=0;i<outputs.size();++i){
        auto& w=inputs[i];
        if(!w.closing||!w.display)continue;
        if(!renderer.detachOutput(i)){more=true;continue;}
        describe(i,true);
        w.display=nullptr;
        outputs[i].reset();
        desktop.close(i);
    }
    return more;
}
void Displays::summarize()const{
    if(report)for(uint32_t i=0;i<outputs.size();++i)if(outputs[i])describe(i,true);
}
} // namespace studio::host
