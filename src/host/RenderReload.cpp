#include "RenderReload.hpp"
#include "runtime/Launch.hpp"

namespace studio::host {
namespace {
void observe(assets::WatchList& files,const Options& o,const RenderProgram& program){
    auto add=[&](const fs::path& path){files.add(path,assets::inspect(path));};
    add(o.ir);
    if(!o.bindings.empty())add(o.bindings);
    for(auto& shader:program.package.shaderModules())
        add(o.ir.parent_path()/".studio"/"renderer"/(shader+".spv"));
    if(program.sources)for(auto& file:program.sources->dependencies)add(file);
}
}
assets::WatchList RenderReload::watch(const Options& o,const RenderProgram& program){
    assets::WatchList files;
    observe(files,o,program);
    return files;
}

RenderReload::RenderReload(const Options& o,const RenderProgram& program)
    :reader([this,&o,files=watch(o,program),native=bool(program.binding),solver=program.solver]
            (std::stop_token stop)mutable{
        assets::WatchList observed;
        bool retry=false;
        for(;;){
            {
                std::unique_lock lock(mailbox);
                changed.wait_for(lock,stop,std::chrono::milliseconds(75),[&]{return active.has_value();});
                if(stop.stop_requested())return;
                if(active){
                    files=std::move(*active);
                    active.reset();
                    observed={};
                }
            }
            // Keep observing the old inputs until the owner explicitly
            // accepts the new cohort. Always consume both sets of stamps.
            bool dirty=files.poll();
            dirty|=observed.poll();
            if(!dirty&&!retry)continue;
            retry=false;
            Candidate next{++requested};
            try{
                next.inputs.add(o.ir,assets::inspect(o.ir));
                if(!o.bindings.empty())next.inputs.add(o.bindings,assets::inspect(o.bindings));
                auto candidate=render::Session::prepare(o.ir);
                if(native){
                    // An arbitrary application factory need not be thread safe.
                    next.program.emplace(std::move(candidate));
                }else{
                    next.checked.emplace(checkRenderer(o,std::move(candidate),nullptr,solver,&next.inputs));
                    observe(next.inputs,o,*next.checked);
                }
            }catch(const fs::filesystem_error& file){
                next.error=std::current_exception();
                // A new module or imported file can be installed after its
                // referring document. Its arrival must wake a failed edit.
                if(!file.path1().empty()){
                    try{next.inputs.add(file.path1(),assets::inspect(file.path1()));}catch(...){}
                }
            }catch(...){next.error=std::current_exception();}
            observed=next.inputs;
            if(stop.stop_requested())return;
            if(files.poll()||observed.poll()){
                retry=true;
                continue;
            }
            std::lock_guard lock(mailbox);
            pending.emplace(std::move(next));
            ready=true;
        }
    }){}

std::optional<RenderReload::Candidate> RenderReload::take(){
    if(!ready)return {};
    std::unique_lock lock(mailbox,std::try_to_lock);
    if(!lock||!pending)return {};
    ready=false;
    return std::exchange(pending,{});
}
void RenderReload::accepted(assets::WatchList files){
    std::lock_guard lock(mailbox);
    active.emplace(std::move(files));
    changed.notify_one();
}
}
