#define SDL_MAIN_HANDLED
#include "RenderProgram.hpp"
#include "RenderReload.hpp"
#include "bindings/File.hpp"
#include "Desktop.hpp"
#include "core/Cadence.hpp"
#include "Outputs.hpp"
#include "Targets.hpp"
#include "xr/Frame.hpp"
#include <SDL3/SDL.h>
#include "LaunchEvents.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <set>

namespace studio::host {
namespace {
using Program=render::Session::Prepared;
std::string filename(const Program& package,uint32_t i,const std::string& output){
    auto prefix=package.units().size()==1?std::string{}:package.units()[i]+".";
    return prefix+output+".bin";
}
struct DestinationName {std::string unit,output;};
DestinationName resolve(const Program& program,std::string_view label,bool projection,VkFormat format={}){
    std::optional<DestinationName> chosen;
    auto units=program.units();
    for(uint32_t i=0;i<units.size();++i){
        const auto& ir=program.plan(i).description();
        for(uint32_t j=0;j<ir.outputs.size();++j){
            const auto& out=ir.outputs[j];
            if(!label.empty()&&units[i]!=label&&out.name!=label)continue;
            if(!program.terminal(i,j)||out.view.count!=(projection?2u:1u))continue;
            auto& r=ir.resources[out.view.index];
            if(r.depth||r.cube.value_or(false)||r.samples!=1||r.mips!=1||r.layers!=out.view.count||r.initial||r.format==wire::RenderFormat::Buffer)
                continue;
            const bool linear=r.semantic==wire::RenderSemantic::Linear;
            const bool display=r.semantic==wire::RenderSemantic::Display&&r.format==wire::RenderFormat::R8G8B8A8;
            if(!display&&!linear)continue;
            const bool srgb=format==VK_FORMAT_R8G8B8A8_SRGB||format==VK_FORMAT_B8G8R8A8_SRGB;
            if(format&&(srgb?!linear:!display))continue;
            if(chosen){
                // Admission before device selection can see both a linear
                // and a display-encoded root. The actual format chooses one.
                if(!format)continue;
                throw std::invalid_argument("Ambiguous Renderer display output "+std::string(label));
            }
            chosen=DestinationName{units[i],out.name};
        }
    }
    ensure(chosen.has_value(),"No terminal Renderer "+std::string(projection?"projection":"window")+
                             " color output for "+std::string(label));
    return std::move(*chosen);
}
std::vector<Target> outputs(const Program& program,Displays& displays,XrHost* xr,std::string_view projection){
    std::vector<Target> routes;
    auto config=displays.configuration();
    auto events=displays.events();
    for(uint32_t i=0;i<config.size();++i){
        auto& p=*events[i].display;
        const auto& w=config[i];
        auto mode=w.optional?Present::Wait::Optional:Present::Wait::Required;
        ensure(p.resize(mode)||w.optional,"Window has no drawable surface");
        auto adapter=windowOutput(p,w.target.empty()?std::string_view("desktop"):w.target,mode);
        auto name=resolve(program,w.target,false,p.format);
        routes.push_back({std::move(name.unit),std::move(name.output),adapter});
    }
    if(xr){
        auto name=resolve(program,projection,true,xr->format());
        auto adapter=projectionOutput(*xr,projection.empty()?std::string_view("projection"):projection);
        routes.push_back({std::move(name.unit),std::move(name.output),adapter});
    }
    return routes;
}
bool active(Displays& displays,bool projection){
    auto windows=displays.events();
    if(windows.empty())return true;
    SDL_Event e;
    while(SDL_PollEvent(&e)){
        if(e.type==SDL_EVENT_QUIT||(e.type==SDL_EVENT_KEY_DOWN&&e.key.key==SDLK_ESCAPE))return false;
        if(e.type<SDL_EVENT_WINDOW_FIRST||e.type>SDL_EVENT_WINDOW_LAST)continue;
        auto it=std::ranges::find(windows,e.window.windowID,&InputWindow::id);
        if(it==windows.end()||it->closing)continue;
        auto& w=*it->display;
        switch(e.type){
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                if(!it->optional)return false;
                it->closing=true;
                SDL_HideWindow(w.window);
                w.changed(0,0);
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:w.changed(e.window.data1,e.window.data2);break;
            case SDL_EVENT_WINDOW_MINIMIZED:w.changed(0,0);break;
            case SDL_EVENT_WINDOW_MAXIMIZED:case SDL_EVENT_WINDOW_RESTORED:w.changed(1,1);break;
            default:break;
        }
    }
    return projection||std::ranges::any_of(windows,[](auto& w){return !w.closing;});
}
struct Output {
    render::Unit unit;
    uint32_t port;
    fs::path path;
};
struct ExtensionTotals {
    uint64_t calls{},dispatches{},prefixes{},submissions{},waits{},history{},ownership{},internal{},copies{};
    uint64_t libraries{},instances{},handles{},shared{},privateBytes{};
    void add(const render::PassCosts& c,const render::PassCosts& before){
        calls+=c.calls-before.calls;
        dispatches+=c.dispatches-before.dispatches;
        prefixes+=c.hostPrefixes-before.hostPrefixes+c.recoverySubmissions-before.recoverySubmissions;
        submissions+=c.queueSubmissions-before.queueSubmissions;
        waits+=c.gpuWaits-before.gpuWaits;
        history+=c.historyBarriers-before.historyBarriers;
        ownership+=c.ownershipBarriers-before.ownershipBarriers;
        internal+=c.internalBarriers-before.internalBarriers;
        copies+=c.copyBytes-before.copyBytes;
        libraries+=c.libraries;instances+=c.instances;handles+=c.importedHandles;
        shared+=c.importedBytes;privateBytes+=c.persistentBytes+c.workspaceBytes;
    }
};
struct Totals {
    uint64_t draws{},dispatches{},traces{},barriers{},allocations{},resident{},upload{},read{},copy{},builds{},hits{};
    void add(const render::Costs& c,const render::Costs& previous){
        draws+=c.draws-previous.draws;dispatches+=c.dispatches-previous.dispatches;traces+=c.traces-previous.traces;
        if(c.submissions!=previous.submissions)barriers+=uint64_t(c.graph.bufferBarriers)+c.graph.imageBarriers;
        allocations+=c.resources.allocations-previous.resources.allocations;
        resident+=c.resources.allocatedBytes;
        upload+=c.resources.uploadBytes-previous.resources.uploadBytes;
        read+=c.resources.readbackBytes-previous.resources.readbackBytes;
        copy+=c.resources.copiedBytes-previous.resources.copiedBytes;
        builds+=c.pipelineBuilds-previous.pipelineBuilds;
        hits+=c.pipelineHits-previous.pipelineHits;
    }
};
// Bind names once per session generation. Window suspension does not consume
// a scheduled request. A missed wall deadline uses the newest sample only.
struct EventSources {
    struct Source {
        const wire::LaunchEvent* definition;
        render::Event event;
        PeriodicClock cadence;
        size_t next{};
    };
    std::vector<Source> sources;
    std::vector<render::Signal> pending;
    uint64_t issued{},skipped{};
    EventSources(const Options& o,render::Session& session){
        if(!o.eventSources)return;
        for(const auto& e:o.eventSources->sources){
            auto& src=sources.emplace_back(Source{&e,session.event(e.name)});
            if(e.frequencyHz)src.cadence.start(o.seek,*e.frequencyHz);
        }
        pending.reserve(sources.size());
    }
    void reconnect(const render::Connections& session){
        for(auto& src:sources)src.event=session.event(src.definition->name);
    }
    std::span<const render::Signal> sample(uint32_t frame,double seconds){
        pending.clear();
        for(auto& src:sources){
            if(const auto& frames=src.definition->frames){
                if(src.next==frames->size()||(*frames)[src.next]!=frame)continue;
                ++src.next;
            }else{
                auto due=src.cadence.take(seconds);
                if(!due)continue;
                skipped+=due.skipped;
            }
            pending.push_back({src.event,uint64_t(frame)+1});
        }
        issued+=pending.size();
        return pending;
    }
};
struct Pending {
    bool valid{};
    uint32_t frame{};
    double recordMs{};
    Totals totals;
    ExtensionTotals extensions;
    gpu::TimelinePoint point{};
    std::vector<std::pair<render::Unit,render::Receipt>> receipts;
};
struct Bindings {
    uint32_t count;
    std::vector<render::Unit> units;
    std::vector<render::Receipt> last;
    std::vector<render::Costs> previous;
    std::vector<Output> files;
    Bindings(const Options& o,const Program& program,const render::Connections& keys,
             const Bindings* old=nullptr)
        :count(uint32_t(program.units().size())),units(count),last(count),previous(count){
        for(uint32_t i=0;i<count;++i){
            auto unit=units[i]=keys.unit(program.units()[i]);
            if(old)if(auto prior=keys.retained(unit)){
                last[i]=old->last.at(prior->index);
                previous[i]=old->previous.at(prior->index);
            }
            auto& plan=program.plan(i);
            if(!o.readback.empty())for(auto& output:plan.description().outputs)if(output.readback)
                files.push_back({unit,plan.output(output.name),o.readback/filename(program,i,output.name)});
        }
    }
};
void sampleInputs(render::Pulse& pulse,RenderSources* sources,const StereoView* eyes,
                  bool profile,Clock::duration& sampled){
    if(!sources)return;
    const auto begin=profile?Clock::now():Clock::time_point{};
    auto published=sources->sample(pulse.sample,eyes);
    if(profile)sampled+=Clock::now()-begin;
    pulse.sources=published.inputs;
    pulse.acceleration=published.acceleration;
}

// All temporary spans below borrow the candidate's own vectors. Only a
// successful review moves those vectors into the live playback state.
bool review(const Options& o,Device& d,RenderReload& reader,RenderReload::Candidate& reply,
            render::Session& session,RenderProgram& live,Targets& targets,Bindings& bindings,
            EventSources& events,render::Pulse& pulse,const StereoView* eyes,Clock::duration& sampled){
    const auto frame=uint32_t(pulse.sample.sequence-1);
    const auto revision=reply.revision;
    bool installed=false;
    try{
        if(reply.error)std::rethrow_exception(reply.error);
        if(!reader.current(revision))return false;
        if(reply.program)
            reply.checked.emplace(checkRenderer(o,std::move(*reply.program),live.binding,live.solver));
        auto& candidate=reply.checked.value();
        auto& next=candidate.sources;
        auto watched=reply.program?RenderReload::watch(o,candidate):std::move(reply.inputs);
        auto package=targets.bind(candidate.package);
        Targets::Rebind outputs(targets);
        auto signals=events;
        std::optional<Bindings> resolved;
        render::Pulse trial=pulse;
        size_t reused{};
        Clock::duration cost{};
        installed=session.stage(package,[&](const render::Connections& keys)->std::optional<render::Pulse>{
            if(!reader.current(revision))return {};
            resolved.emplace(o,candidate.package,keys,&bindings);
            trial.destinations=outputs.review(keys);
            signals.reconnect(keys);
            trial.events=signals.sample(frame,trial.sample.seconds);
            if(next){
                if(!o.bindings.empty()&&live.sources)
                    reused=bindings::activateReplacement(d,*next,*live.sources);
                else next->activate(d);
                next->reconnect(keys);
            }
            if(!reader.current(revision)||watched.poll())return {};
            sampleInputs(trial,next.get(),eyes,o.profile,cost);
            if(!reader.current(revision))return {};
            return trial;
        });
        if(!installed)return false;
        outputs.apply();
        bindings=std::move(*resolved);
        events=std::move(signals);
        live=std::move(candidate);
        pulse=trial;
        sampled+=cost;
        reader.accepted(std::move(watched));
        std::cout<<"renderer_watch installed="<<revision<<" frame="<<frame<<" retained_sources="<<reused
                 <<" installation="<<session.installation()<<std::endl;
        return true;
    }catch(const std::exception& error){
        if(installed)throw;
        std::cout<<"renderer_watch rejected="<<revision<<" frame="<<frame<<" installation="<<session.installation()
                 <<" reason="<<error.what()<<std::endl;
        return false;
    }
}
}
void checkTargets(const Options& o,const Program& p,const wire::HostSurfaces* config){
    if(!config){
        if(!o.headless)resolve(p,{},false);
        if(o.xr)resolve(p,{},true);
        return;
    }
    std::set<std::string_view> names;
    auto check=[&](const std::string& name,bool xr){
        ensure(!name.empty()&&names.insert(name).second,"Missing or duplicate Renderer output name");
        resolve(p,name,xr);
    };
    for(auto& w:config->windows){
        ensure(!w.title||(!w.title->empty()&&w.title->find_first_of("\r\n\0",0,3)==w.title->npos),
               "Invalid Renderer window title");
        check(w.target,false);
    }
    if(config->projectionTarget)check(*config->projectionTarget,true);
}
static void checkSources(const Program& package,const RenderSources* sources){
    if(!sources){
        ensure(package.sources().empty()&&!package.requiresAcceleration(),
            "Unbound Renderer inputs require a native source or runtime binding");
        return;
    }
    std::set<std::string_view> missing(package.sources().begin(),package.sources().end());
    std::set<std::pair<std::string_view,std::string_view>> scenes;
    for(uint32_t i=0;i<package.units().size();++i){
        const auto& plan=package.plan(i);
        for(auto port:plan.accelerationInputs())
            scenes.emplace(package.units()[i],std::get<wire::RenderAcquire>(plan.description().steps[port].value).name);
    }
    for(const auto& name:sources->inputs)
        ensure(missing.erase(name)!=0,"Unknown or duplicate Renderer input "+name);
    for(const auto& [unit,name]:sources->scenes)
        ensure(scenes.erase({unit,name})!=0,"Unknown or duplicate Renderer scene "+unit+"/"+name);
    if(!missing.empty())throw std::invalid_argument("Missing Renderer input "+std::string(*missing.begin()));
    if(!scenes.empty())throw std::invalid_argument("Missing Renderer scene "+std::string(scenes.begin()->first)+
                                                  "/"+std::string(scenes.begin()->second));
}
RenderProgram checkRenderer(const Options& o,Program package,const RenderBinding* binding,const PhysicsProvider* solver,
                            assets::WatchList* readerInputs){
    ensure((!o.frames||o.frames>o.warmup)&&(!o.warmup||!o.metrics.empty()),"Invalid Renderer frame or warmup count");
    std::unique_ptr<RenderSources> sources;
    const SourceSchedule schedule{o.fps,o.seek,o.xr,solver,readerInputs!=nullptr,o.watch};
    if(!o.bindings.empty()){
        ensure(!binding,"--bindings conflicts with native Renderer sources");
        sources=bindings::prepare(package,schedule,o.bindings,readerInputs);
    }else if(binding){
        sources=binding->prepare(package,schedule);
        ensure(bool(sources),"Renderer binding returned no sources");
    }
    checkSources(package,sources.get());
    auto protectInputs=[&](const fs::path& output){
        if(!sources||output.empty())return;
        const auto target=fs::weakly_canonical(output);
        for(const auto& input:sources->dependencies){
            std::error_code ec;
            ensure(!fs::equivalent(target,input,ec)&&_wcsicmp(target.c_str(),fs::weakly_canonical(input).c_str())!=0,
                   "Renderer output aliases a bound input "+pathText(input));
        }
    };
    protectInputs(o.metrics);
    if(o.budgetUs!=UINT32_MAX){
        const auto required=package.minimumBudgetUs();
        ensure(required,"--budget-us requires a progressive Renderer program");
        ensure(o.budgetUs>=required,"Insufficient --budget-us for a single progressive dispatch");
    }
    checkLaunchEvents(o,package.events(),"Renderer");
    if(o.readback.empty())return {std::move(package),std::move(sources),binding,solver};
    std::set<std::string> paths;
    for(uint32_t i=0;i<package.units().size();++i){
        for(auto& out:package.plan(i).description().outputs)if(out.readback){
            auto file=filename(package,i,out.name);
            for(auto& c:file)if(c>='A'&&c<='Z')c+=32;
            auto base=file.substr(0,file.find('.'));
            const auto target=fs::weakly_canonical(o.readback/file);
            protectInputs(target);
            for(auto* source:{&o.metrics,&o.ir})if(!source->empty()){
                auto other=fs::weakly_canonical(*source);
                std::error_code ec;
                ensure(!fs::equivalent(target,other,ec)&&_wcsicmp(target.c_str(),other.c_str())!=0,
                       "Renderer export aliases another file "+file);
            }
            ensure(paths.insert(file).second&&!base.empty()&&base!="aux"&&base!="prn"&&base!="con"&&base!="nul"&&
                !(base.size()==4&&(base.starts_with("com")||base.starts_with("lpt"))&&base[3]>='0'&&base[3]<='9'),
                "Reserved or duplicate renderer export "+file);
        }
    }
    ensure(!paths.empty(),"--readback requires a named renderer export");
    return {std::move(package),std::move(sources),binding,solver};
}
int runRenderer(Device& device,const Options& o,RenderProgram& admitted,Displays& displays,
                XrHost* xr,std::string_view projection){
    const auto start=Clock::now();
    auto& program=admitted.package;
    auto& sources=admitted.sources;
    const auto endpoints=outputs(program,displays,xr,projection);
    Targets targets(device,endpoints);
    render::Session session(device,endpoints.empty()?program:targets.bind(program));
    targets.installed(session);
    std::optional<RenderReload> reader;
    if(o.watch)reader.emplace(o,admitted);
    EventSources signals(o,session);
    if(sources){
        sources->activate(device);
        sources->reconnect(session.connections());
    }
    if(o.profile)session.enableTiming();
    Bindings layout(o,program,session.connections());
    auto& [count,units,last,previous,files]=layout;
    std::ofstream metrics;
    bool passMetrics=o.watch;
    if(!o.metrics.empty()){
        fs::create_directories(o.metrics.parent_path());
        metrics.open(o.metrics);
        ensure(bool(metrics),"Cannot open renderer metrics");
        for(uint32_t i=0;!passMetrics&&i<count;++i)
            passMetrics=std::ranges::any_of(program.plan(i).description().steps,[](const auto& step){
                return std::holds_alternative<wire::RenderExternal>(step.value);
            });
        metrics<<"frame,record_submit_ms,wait_ms,gpu_ms,submissions,draws,dispatches,traces,barriers,"
                 "allocations,allocated_bytes,upload_bytes,readback_bytes,copy_bytes,pipeline_builds,pipeline_hits";
        if(passMetrics)metrics<<",pass_calls,pass_dispatches,vulkan_submissions,external_submissions,external_waits,"
            "history_barriers,ownership_barriers,pass_barriers,pass_copy_bytes,pass_libraries,pass_instances,"
            "imported_handles,shared_bytes,pass_private_bytes";
        metrics<<'\n';
    }
    const double load=millis(start);
    // Deterministic indexed playback finishes the previous pulse before
    // sampling its histories. Standalone graphs still pipeline command slots.
    std::array<Pending,2> pending{};
    uint32_t depth=count>1||xr?1u:2u;
    for(auto& slot:pending)slot.receipts.reserve(count);
    double waits=0,measured=0;
    uint64_t total=0,rejected=0,deferred=0;
    auto retire=[&](Pending& slot){
        if(!slot.valid)return;
        double wait=0;
        if(slot.point){
            auto t=Clock::now();
            STUDIO_VK(device.wait(slot.point,30'000'000'000ull));
            session.poll();
            wait=millis(t);
        }
        waits+=wait;
        double ms=0;
        if(o.profile)for(auto& [u,receipt]:slot.receipts)ms+=session.gpuMilliseconds(u,receipt).value();
        measured+=ms;
        if(metrics.is_open()&&slot.frame>=o.warmup){
            const auto& [draws,dispatches,traces,barriers,allocations,resident,upload,read,copy,builds,hits]=slot.totals;
            metrics<<slot.frame<<','<<slot.recordMs<<','<<wait<<',';
            if(o.profile)metrics<<ms;
            metrics<<','<<slot.receipts.size()<<','<<draws<<','<<dispatches<<','<<traces<<','<<barriers
                   <<','<<allocations<<','<<resident<<','<<upload<<','<<read<<','<<copy<<','<<builds<<','<<hits;
            if(passMetrics){
                auto& p=slot.extensions;
                metrics<<','<<p.calls<<','<<p.dispatches<<','<<slot.receipts.size()+p.prefixes
                       <<','<<p.submissions<<','<<p.waits<<','<<p.history<<','<<p.ownership<<','<<p.internal
                       <<','<<p.copies<<','<<p.libraries<<','<<p.instances<<','<<p.handles
                       <<','<<p.shared<<','<<p.privateBytes;
            }
            metrics<<'\n';
        }
        slot.valid=false;slot.point={};slot.receipts.clear();
    };
    uint32_t frame=0;
    Clock::duration sampled{};
    if(reader)std::cout<<"renderer_watch ready installation="<<session.installation()<<std::endl;
    while((!o.frames||frame<o.frames)&&active(displays,xr!=nullptr)&&(!xr||!xr->closing())){
        auto& slot=pending[frame%depth];
        retire(slot);
        if(!targets.probe()){SDL_Delay(5);continue;}
        if(targets.needsBinding()){
            for(uint32_t n=0;n<depth;++n)retire(pending[(frame+n)%depth]);
            session.replace(targets.bind(program));
            targets.installed(session);
            signals.reconnect(session.connections());
            if(sources)sources->reconnect(session.connections());
            std::ranges::fill(last,render::Receipt{});
            for(uint32_t i=0;i<count;++i){
                units[i]=session.unit(program.units()[i]);
                previous[i]=session.costs(units[i]).executor;
            }
            for(auto& file:files)file.unit=units[file.unit.index];
        }
        XrFrame projectionFrame{xr};
        StereoView eyes{};
        if(xr){
            projectionFrame.active=xr->begin(eyes);
            if(!projectionFrame.active){SDL_Delay(1);continue;}
        }
        auto t=Clock::now();
        render::Pulse pulse{{1,1,uint64_t(frame)+1,o.seek+double(frame)/o.fps,xr?xr->predictedTimeNs():0}};
        if(!targets.acquire(frame%depth,pulse.sample)){SDL_Delay(1);continue;}
        std::span<const render::Decision> outcomes;
        try{
            pulse.destinations=targets.presentations();
            pulse.budgetUs=o.budgetUs;
            bool reviewed=false;
            if(reader)if(auto candidate=reader->take()){
                for(uint32_t n=0;n<depth;++n)retire(pending[(frame+n)%depth]);
                reviewed=review(o,device,*reader,*candidate,session,admitted,targets,layout,
                                signals,pulse,xr?&eyes:nullptr,sampled);
            }
            if(!reviewed){
                pulse.events=signals.sample(frame,pulse.sample.seconds);
                sampleInputs(pulse,sources.get(),xr?&eyes:nullptr,o.profile,sampled);
            }
            outcomes=session.advance(pulse);
        }catch(...){targets.finish();throw;}
        targets.finish();
        if(xr){
            const auto& name=endpoints.back().unit;
            projectionFrame.finish(session.decision(session.unit(name)).receipt.has_value());
        }
        slot.frame=frame;slot.valid=true;
        for(uint32_t i=0;i<count;++i){
            const auto& result=outcomes[i];
            rejected+=result.rejected!=0;
            if(result.state==render::Delivery::Idle)continue;
            if(result.state==render::Delivery::Deferred){++deferred;continue;}
            if((result.state==render::Delivery::Missing||result.state==render::Delivery::Paused)&&
               targets.optional(units[i]))continue;
            if(!result.receipt)throw std::runtime_error("Renderer submission unavailable for "+program.units()[i]);
            auto receipt=last[i]=*result.receipt;
            slot.receipts.emplace_back(units[i],receipt);
            if(slot.point.value<receipt.point.value)slot.point=receipt.point;
            ++total;
        }
        slot.recordMs=millis(t);
        if(metrics.is_open()){
            slot.totals={};
            if(passMetrics)slot.extensions={};
            for(uint32_t i=0;i<count;++i){
                auto now=session.costs(units[i]).executor;
                slot.totals.add(now,previous[i]);
                if(passMetrics)slot.extensions.add(now.extensions,previous[i].extensions);
                previous[i]=now;
            }
        }
        auto required=count>1||xr?1u:2u;
        if(depth!=required){retire(slot);depth=required;}
        ++frame;
    }
    for(uint32_t n=0;n<depth;++n)retire(pending[(uint64_t(frame)+n)%depth]);
    if(metrics.is_open()){metrics.close();ensure(bool(metrics),"Cannot write renderer metrics");}
    ensure(frame||files.empty(),"No renderer frames to export");
    // Validate every requested publication before opening any destination.
    // An unfinished progressive request has a receipt but no final readback.
    std::vector<std::span<const std::byte>> contents;
    contents.reserve(files.size());
    for(const auto& file:files){
        const auto& receipt=last[file.unit.index];
        ensure(receipt.point.value!=0,"No Renderer sample for "+pathText(file.path));
        auto bytes=session.read(file.unit,receipt,file.port);
        ensure(bytes.has_value(),"No completed Renderer readback for "+pathText(file.path));
        contents.push_back(*bytes);
    }
    if(!files.empty())fs::create_directories(o.readback);
    for(size_t i=0;i<files.size();++i){
        const auto& file=files[i];
        auto bytes=contents[i];
        std::ofstream dest(file.path,std::ios::binary);
        dest.write(reinterpret_cast<const char*>(bytes.data()),std::streamsize(bytes.size()));
        dest.close();ensure(bool(dest),"Cannot write renderer export "+pathText(file.path));
    }
    std::cout<<"renderer frames="<<frame<<" programs="<<count<<" submissions="<<total
             <<" load_ms="<<load<<" wait_ms="<<waits<<" exports="<<files.size();
    if(o.profile)std::cout<<" gpu_ms="<<measured;
    if(o.eventSources)std::cout<<" event_signals="<<signals.issued<<" skipped_deadlines="<<signals.skipped
        <<" rejected_requests="<<rejected<<" deferred="<<deferred;
    std::cout<<'\n';
    if(sources&&o.profile){
        std::cout<<"renderer_inputs samples="<<frame<<" sample_ms="
            <<std::chrono::duration<double,std::milli>(sampled).count();
        sources->report(std::cout);
        std::cout<<'\n';
    }
    return 0;
}
} // namespace studio::host
