#include "Session.hpp"
#include "Compiled.hpp"
#include "core/Document.hpp"
#include "core/Cadence.hpp"
#include "contracts/generated/RendererIRJson.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include <cmath>
#include <set>

namespace studio::render {
namespace {
using Trigger=wire::RenderTrigger;
using Policy=wire::RenderSelection;
constexpr uint32_t none=UINT32_MAX;
void require(bool ok,std::string_view message){
    if(!ok)throw std::invalid_argument(std::string(message));
}
template<class F>decltype(auto) atPipeline(const std::string& name,F&& f){
    try{return f();}
    catch(const std::invalid_argument& e){throw std::invalid_argument("Pipeline "+name+" / "+e.what());}
    catch(const std::runtime_error& e){throw std::runtime_error("Pipeline "+name+" / "+e.what());}
}
void validName(const std::string& name){
    require(!name.empty()&&name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==name.npos,
        "Invalid renderer identifier "+name);
}
uint32_t indexOf(std::span<const std::string> labels,std::string_view name){
    auto it=std::ranges::find(labels,name);
    return it==labels.end()?none:uint32_t(it-labels.begin());
}
uint32_t lookup(std::span<const std::string> labels,std::string_view name){
    auto id=indexOf(labels,name);
    require(id!=none,"Unknown renderer name "+std::string(name));
    return id;
}
struct Names {
    std::vector<std::string> labels;
    uint32_t find(std::string_view name)const{
        return indexOf(labels,name);
    }
    uint32_t requireId(std::string_view name)const{
        return lookup(labels,name);
    }
    uint32_t intern(const std::string& name){
        auto id=find(name);
        if(id!=none)return id;
        labels.push_back(name);
        return uint32_t(labels.size()-1);
    }
};
struct Link {
    uint32_t port,peer=none,output=none,host=none;
    Policy policy{};
    double maximumAge{};
};
struct Definition {
    wire::RenderUnit config;
    Plan program;
    uint32_t event=none;
    std::vector<Link> ports;
    std::vector<uint32_t> scenes;
    std::optional<Surface> surface;
};
struct History {
    Receipt receipt{};
    Sample sample{};
    uint64_t ordinal{},request{};
    bool completed{},visible{};
};
// The execution state can be moved to another index on a compatible
// installation. All references to peers are owned by the new Definition.
struct Track {
    Executor executor;
    std::vector<History> slots;
    PeriodicClock cadence;
    SessionCosts costs{};
    std::vector<Input> values;
    std::vector<AccelerationInput> scenes;
    std::vector<Selection> selected;
    Sample frozen{};
    uint64_t request{},lastRequest{};
    uint32_t iteration{},next{};
    bool paused{};
    Track(PipelineCache& cache,const Definition& d,const Executor::Prior& prior):
        executor(cache,d.program,d.config.slots,d.surface,prior),
        slots(d.config.slots),values(d.ports.size()),scenes(d.scenes.size()),selected(d.ports.size()){}
    bool poll(){
        bool idle=true;
        for(auto& slot:slots)if(slot.receipt.point&&!slot.completed){
            slot.completed=executor.ready(slot.receipt);
            idle&=slot.completed;
        }
        return idle&&executor.queueIdle();
    }
    void release(){
        std::ranges::fill(values,Input{});
        std::ranges::fill(scenes,AccelerationInput{});
        request=0;iteration=0;frozen={};
    }
    void clear(){
        for(auto& slot:slots)slot.visible=false;
        executor.resetHistories();
        cadence.stop();
        if(request)++costs.cancelled;
        release();
    }
    const History* history(Policy mode,const Sample& t,uint64_t exact)const{
        const History* pick=nullptr;
        for(auto& v:slots){
            if(!v.visible||v.sample.origin!=t.origin||v.sample.epoch!=t.epoch||
               v.sample.seconds>t.seconds||v.sample.sequence>t.sequence)continue;
            if(mode==Policy::Latest&&!v.completed)continue;
            if(mode==Policy::Exact&&v.sample.sequence!=exact)continue;
            if(!pick||v.ordinal>pick->ordinal)pick=&v;
        }
        return pick;
    }
    std::optional<Receipt> issue(Sample sample,uint64_t token,Presentation* destination,HostCopies copies){
        for(uint32_t j=0;j<slots.size();++j){
            auto i=uint32_t((next+j)%slots.size());
            auto& history=slots[i];
            if(history.receipt.point&&!history.completed)continue;
            auto receipt=destination?executor.drawTo(i,destination->destination,values,scenes,&sample):
                                     executor.execute(i,values,scenes,copies,&sample);
            if(!receipt)continue;
            if(destination)destination->accepted=receipt;
            next=uint32_t((i+1)%slots.size());
            history={*receipt,sample,++costs.accepted,token,false,true};
            return receipt;
        }
        return {};
    }
};
struct Task {
    std::shared_ptr<Track> track;
    bool due{},continuing{};
    uint64_t exact{};
    std::vector<const AccelerationInput*> imported;
    Presentation* destination{};
};
struct Group {
    uint64_t owner=freshSourceId();
    Names units,events,sources;
    std::vector<Definition> definitions;
    std::vector<uint32_t> order;
    std::vector<Task> tasks;
    std::vector<Decision> results;
    std::vector<const HostValue*> input;
    std::vector<const Signal*> pulses;
    std::vector<uint8_t> dirty;
    Sample previous{};
    template<class T> uint32_t checked(SessionKey<T> key,size_t size)const{
        require(key.owner==owner&&key.index<size,"Stale renderer session binding");
        return key.index;
    }
    uint32_t id(Unit u)const{return checked(u,tasks.size());}
    Track& track(Unit u)const{return *tasks[id(u)].track;}
    void compileOrder(){
        std::vector<uint32_t> path;
        std::vector<bool> done(definitions.size());
        auto visit=[&](auto&& self,uint32_t i)->void{
            if(done[i])return;
            auto at=std::ranges::find(path,i);
            if(at!=path.end()){
                std::string message="Current dependency cycle ";
                for(;at!=path.end();++at)message+=units.labels[*at]+" -> ";
                throw std::invalid_argument(message+units.labels[i]);
            }
            path.push_back(i);
            for(auto& link:definitions[i].ports)
                if(link.peer!=none&&link.policy==Policy::Current)self(self,link.peer);
            path.pop_back();done[i]=true;
            order.push_back(i);
        };
        // Reserve foreground work before progressive steps. The admission
        // rule below excludes current dependencies on unfinished requests.
        for(uint32_t i=0;i<definitions.size();++i)
            if(definitions[i].config.trigger!=Trigger::Progressive)visit(visit,i);
        for(uint32_t i=0;i<definitions.size();++i)visit(visit,i);
        tasks.resize(definitions.size());results.resize(tasks.size());dirty.resize(tasks.size());
        for(uint32_t i=0;i<tasks.size();++i)tasks[i].imported.resize(definitions[i].scenes.size());
        input.resize(sources.labels.size());pulses.resize(events.labels.size());
    }
    void propagate(){
        bool changed;
        do{
            changed=false;
            for(uint32_t i=0;i<dirty.size();++i)if(!dirty[i]){
                for(auto& link:definitions[i].ports)if(link.peer!=none&&dirty[link.peer]){
                    dirty[i]=1;changed=true;break;
                }
            }
        }while(changed);
    }
    void invalidate(uint32_t index){
        std::ranges::fill(dirty,0);
        dirty[index]=1;
        propagate();
        for(uint32_t i=0;i<tasks.size();++i)if(dirty[i]){
            tasks[i].track->clear();
            results[i]={};
        }
    }
};
void checkClock(const wire::RenderUnit& p){
    const bool fixed=p.trigger==Trigger::Fixed;
    const bool progressive=p.trigger==Trigger::Progressive;
    require(fixed==bool(p.frequencyHz)&&(!fixed||std::isfinite(*p.frequencyHz)),p.name+" invalid frequency");
    require((p.trigger==Trigger::Event||progressive)==bool(p.event),p.name+" invalid event");
    if(p.event)validName(*p.event);
    require(progressive||!p.finalReadback,p.name+" finalReadback requires progressive");
    require(progressive==bool(p.budgetUs)&&progressive==bool(p.iterations),p.name+" invalid progressive request");
}
bool compatible(const wire::RenderUnit& a,const wire::RenderUnit& b){
    return a.trigger!=Trigger::Progressive&&(a.trigger==Trigger::Display||
        (a.trigger==b.trigger&&a.frequencyHz==b.frequencyHz&&a.event==b.event));
}
}

struct Session::State {
    bool timed{},reviewing{};
    void writable()const{require(!reviewing,"Cannot mutate a session during staging");}
    static Connections names(const Group& g){return {g.owner,g.units.labels,g.events.labels,g.sources.labels};}
    PipelineCache cache;
    Group group;
    std::vector<std::shared_ptr<Track>> retired;
    explicit State(Device& d,uint32_t capacity):cache(d,capacity){}
    static Group prepare(core::Document&& document){
        const auto& path=document.path();
        auto json=std::move(document).take();
        wire::RenderSession doc;
        if(json.at("format")==wire::RendererIR{}.format){
            auto& unit=doc.pipelines.emplace_back();
            unit.name="main";unit.trigger=Trigger::Display;unit.slots=3;
            unit.graph=json.get<wire::RendererIR>();
        }else doc=json.get<wire::RenderSession>();
        json.clear();
        Group g;
        for(auto& unit:doc.pipelines){
            validName(unit.name);
            checkClock(unit);
            require(g.units.intern(unit.name)==g.definitions.size(),"Duplicate pipeline "+unit.name);
            auto graph=atPipeline(unit.name,[&]{return Plan::fromChecked(std::move(unit.graph),path);});
            unit.graph={};
            auto& d=g.definitions.emplace_back(Definition{std::move(unit),std::move(graph)});
            if(d.config.event)d.event=g.events.intern(*d.config.event);
            for(auto id:d.program.data_->external)d.ports.push_back({id});
            d.scenes=d.program.data_->importedScenes;
        }
        for(auto& d:g.definitions){
            const auto& unit=d.config;
            for(auto& binding:unit.links){
                const auto id=d.program.input(binding.input);
                auto it=std::ranges::find(d.ports,id,&Link::port);
                auto site=binding.producer+"."+binding.output+" -> "+unit.name+"."+binding.input;
                require(it!=d.ports.end()&&it->peer==none,site+" duplicate or unused input");
                it->peer=g.units.requireId(binding.producer);
                auto& from=g.definitions[it->peer];
                it->output=from.program.output(binding.output);
                const auto& output=from.program.description().outputs[it->output];
                const auto& v=output.view;
                const auto& a=from.program.description().resources[v.index];
                const auto& b=d.program.description().resources[id];
                require(!output.readback&&a.format==b.format&&a.semantic==b.semantic&&a.samples==b.samples&&
                    (a.format==wire::RenderFormat::Buffer?v.count==b.width&&
                       (from.program.data_->storage[v.index].usage&d.program.data_->storage[id].usage)==d.program.data_->storage[id].usage:
                       b.mips==1&&outputShape(a,v)==imageShape(b)&&v.count==b.layers&&std::max(1u,a.width>>v.mip)==b.width&&std::max(1u,a.height>>v.mip)==b.height),
                    site+" incompatible view, semantic or usage");
                const auto policy=it->policy=binding.selection;
                require((policy==Policy::Latest)==bool(binding.maxAgeUs),site+" invalid maximum age");
                it->maximumAge=double(binding.maxAgeUs.value_or(0))*1.e-6;
                if(policy==Policy::Current)require(compatible(from.config,unit),site+" incompatible clocks");
                if(policy==Policy::Previous)require(bool(binding.initial),site+" missing initial value");
                if(binding.initial){
                    require(policy==Policy::Latest||policy==Policy::Previous,site+" unexpected initial value");
                    validName(*binding.initial);
                    it->host=g.sources.intern(*binding.initial);
                }
            }
            for(auto& link:d.ports)if(link.peer==none)
                link.host=g.sources.intern(unit.name+"/"+d.program.description().resources[link.port].name);
        }
        g.compileOrder();
        return g;
    }
    void poll(){
        std::erase_if(retired,[](auto& track){return track->poll();});
        for(auto& task:group.tasks)task.track->poll();
    }
    bool install(Group candidate,const Review& review={}){
        writable();
        poll();
        auto& old=group;
        std::vector<bool> retained(old.tasks.size());
        std::vector<uint32_t> indices;
        for(uint32_t i=0;i<candidate.tasks.size();++i){
            auto& d=candidate.definitions[i];
            auto at=old.units.find(d.config.name);
            indices.push_back(at);
            candidate.dirty[i]=at==none||old.definitions[at].config!=d.config||
                old.definitions[at].surface!=d.surface||
                old.definitions[at].program.description()!=d.program.description()||
                !old.definitions[at].program.sameExtensions(d.program);
        }
        candidate.propagate();
        std::vector<std::shared_ptr<Track>> pending;
        for(uint32_t i=0;i<indices.size();++i)if(!candidate.dirty[i]){
            retained[indices[i]]=true;
            candidate.tasks[i].track=old.tasks[indices[i]].track;
        }
        for(uint32_t i=0;i<retained.size();++i)if(!retained[i]&&!old.tasks[i].track->poll())
            pending.push_back(old.tasks[i].track);
        require(retired.size()+pending.size()<=3*wire::RenderSession::max_pipelines,
            "Too many in-flight pipeline replacements");
        std::vector<std::pair<Executor*,Executor*>> reusable;
        for(uint32_t i=0;i<candidate.tasks.size();++i)if(candidate.dirty[i]){
            auto& track=candidate.tasks[i].track;
            auto* previous=indices[i]==none?nullptr:&old.tasks[indices[i]].track->executor;
            track=atPipeline(candidate.definitions[i].config.name,[&]{
                return std::make_shared<Track>(cache,candidate.definitions[i],Executor::Prior(previous));
            });
            if(timed)track->executor.enableTiming();
            if(indices[i]!=none){
                auto& before=*old.tasks[indices[i]].track;
                if(std::ranges::all_of(before.slots,[](const auto& slot){return !slot.receipt.point||slot.completed;}))
                    reusable.emplace_back(&track->executor,&before.executor);
                track->paused=before.paused;
                if(candidate.definitions[i].config.event==old.definitions[indices[i]].config.event)
                    track->lastRequest=before.lastRequest;
            }
        }
        candidate.previous=old.previous;
        retired.reserve(retired.size()+pending.size());
        if(review){
            struct EndReview {bool& active;~EndReview(){active=false;}} guard{reviewing};
            reviewing=true;
            auto keys=names(candidate);
            for(uint32_t i=0;i<indices.size();++i)if(candidate.dirty[i])indices[i]=none;
            keys.previous_=old.owner;
            keys.retained_=indices;
            auto trial=review(keys);
            if(!trial)return false;
            validate(candidate,*trial,true);
        }
        // The owner has accepted the complete cohort. No failed/cancelled
        // review may consume a command pool from an installed track.
        for(auto [next,prior]:reusable)next->takeIdleCommands(*prior);
        for(auto& track:pending){
            // Submitted work retains all of its own inputs until retirement.
            track->release();
            retired.push_back(std::move(track));
        }
        group=std::move(candidate);
        return true;
    }
    static void validate(Group& g,const Pulse& pulse,bool complete=false){
        auto& t=pulse.sample;
        auto& old=g.previous;
        require(t.origin&&t.epoch&&t.sequence&&std::isfinite(t.seconds)&&t.seconds>=0&&t.predictedNs>=0,
            "Invalid session sample");
        if(t.origin==old.origin)require(t.epoch>old.epoch||
            (t.epoch==old.epoch&&t.sequence>old.sequence&&t.seconds>=old.seconds),"Stale session sample");
        std::ranges::fill(g.pulses,nullptr);
        for(auto& signal:pulse.events){
            auto i=g.checked(signal.event,g.pulses.size());
            require(!g.pulses[i]&&signal.request&&signal.exact<=t.sequence,"Invalid session trigger");
            g.pulses[i]=&signal;
        }
        std::ranges::fill(g.input,nullptr);
        for(auto& value:pulse.sources){
            auto i=g.checked(value.source,g.input.size());
            require(!g.input[i],"Multiple writers for session input");
            g.input[i]=&value;
        }
        for(auto& task:g.tasks){
            std::ranges::fill(task.imported,nullptr);
            task.destination=nullptr;
        }
        for(auto& target:pulse.destinations){
            auto index=g.id(target.unit);
            auto& task=g.tasks[index];
            require(pulse.display&&!target.accepted&&!task.destination&&g.definitions[index].surface,
                    "Duplicate, stale or unbound presentation");
            auto& dst=target.destination;
            task.track->executor.checkDestination(dst);
            for(auto& value:pulse.sources)
                require(dst.image->handle!=value.input.sample.image,"Presentation aliases a host input");
            for(auto& other:pulse.destinations){
                if(&target==&other)break;
                auto& b=other.destination;
                require(dst.image->handle!=b.image->handle&&
                    (!dst.ready||(dst.ready!=b.ready&&dst.ready!=b.complete))&&
                    (!dst.complete||(dst.complete!=b.ready&&dst.complete!=b.complete)),
                    "Duplicate acquired image or binary signal");
            }
            task.destination=&target;
        }
        for(auto& value:pulse.acceleration){
            auto i=g.id(value.unit);
            auto& ports=g.definitions[i].scenes;
            auto it=std::ranges::find(ports,value.scene.port);
            require(it!=ports.end(),"Unknown session acceleration input");
            auto& task=g.tasks[i];
            auto& port=task.imported[it-ports.begin()];
            require(!port,"Multiple writers for session acceleration input");
            bool ready=task.track->executor.inputReady(value.scene);
            require(!complete||ready,"Unready candidate acceleration input");
            port=&value.scene;
        }
        // Reject malformed host values before any clock or submission changes.
        for(uint32_t i=0;i<g.tasks.size();++i)for(auto& link:g.definitions[i].ports)
            if(link.host!=none&&g.input[link.host]){
                const auto& value=g.input[link.host]->input;
                auto& executor=g.tasks[i].track->executor;
                bool ready;
                if(value.port==link.port)ready=executor.inputReady(value);
                else{
                    Input routed=value;
                    routed.port=link.port;
                    ready=executor.inputReady(routed);
                }
                require(!complete||ready,"Unready candidate host input");
            }
        if(complete){
            require(std::ranges::find(g.input,nullptr)==g.input.end(),"Missing candidate host input");
            for(auto& task:g.tasks)
                require(std::ranges::find(task.imported,nullptr)==task.imported.end(),"Missing candidate acceleration input");
        }
    }
    void begin(uint32_t index,const Pulse& pulse){
        auto& g=group;
        auto& d=g.definitions[index];
        auto& task=g.tasks[index];
        auto& track=*task.track;
        auto& result=g.results[index];
        task.due=task.continuing=false;
        task.exact=pulse.sample.sequence;
        result={};result.sample=pulse.sample;
        if(track.paused){result.state=Delivery::Paused;return;}
        if(d.config.trigger==Trigger::Display){
            if(!pulse.display)return;
            if(d.surface&&!task.destination){result.state=Delivery::Missing;return;}
        }else if(d.config.trigger==Trigger::Fixed){
            if(!track.cadence.rate())track.cadence.start(pulse.sample.seconds,*d.config.frequencyHz);
            auto sample=track.cadence.take(pulse.sample.seconds);
            if(!sample)return;
            result.skipped=sample.skipped;
            track.costs.skipped+=sample.skipped;
        }else{
            const auto* signal=g.pulses[d.event];
            if(signal){
                if(signal->request<=track.lastRequest){
                    result.rejected=signal->request;
                    result.state=Delivery::Duplicate;
                    ++track.costs.rejected;
                }else{
                    track.lastRequest=signal->request;
                    if(track.request){
                        result.rejected=signal->request;
                        ++track.costs.rejected;
                    }else{
                        result.request=signal->request;
                        if(signal->exact)task.exact=signal->exact;
                    }
                }
            }
            if(track.request){
                result.iteration=track.iteration;
                result.sample=track.frozen;
                result.request=track.request;
                task.continuing=true;
            }else if(!result.request)return;
        }
        task.due=true;
        result.state=Delivery::Idle;
        if(!task.continuing){
            std::ranges::fill(track.selected,Selection{});
            for(uint32_t i=0;i<task.imported.size();++i){
                if(!task.imported[i]){
                    result.state=Delivery::Missing;task.due=false;
                    track.release();
                    return;
                }
                track.scenes[i]=*task.imported[i];
            }
        }
    }
    bool bind(uint32_t index,uint32_t binding,bool current){
        auto& g=group;
        auto& task=g.tasks[index];
        auto& track=*task.track;
        auto& result=g.results[index];
        auto& d=g.definitions[index];
        auto& link=d.ports[binding];
        if(current!=(link.peer!=none&&link.policy==Policy::Current))return true;
        const bool feedback=link.peer==index&&link.policy==Policy::Previous;
        if(task.continuing&&!feedback)return true;
        auto& value=track.values[binding];
        auto& selected=track.selected[binding];
        value={};
        bool fallback=false,expired=false;
        uint64_t sequence=0;
        if(link.peer!=none){
            auto& producer=*g.tasks[link.peer].track;
            if(current){
                auto& receipt=g.results[link.peer].receipt;
                if(!receipt){result.state=Delivery::Missing;return false;}
                value=producer.executor.publish(*receipt,link.output,link.port);
                sequence=g.results[link.peer].sample.sequence;
            }else{
                const auto* history=producer.history(link.policy,result.sample,task.exact);
                // A new progressive request starts its own accumulation.
                if(feedback&&d.config.trigger==Trigger::Progressive&&(!history||history->request!=result.request))
                    history=nullptr;
                if(history&&link.policy==Policy::Latest&&
                    result.sample.seconds-history->sample.seconds>link.maximumAge+1.e-9){
                    ++track.costs.expired;
                    expired=true;history=nullptr;
                }
                if(history){
                    value=producer.executor.publish(history->receipt,link.output,link.port);
                    sequence=history->sample.sequence;
                }else fallback=true;
            }
        }
        if(!value.lease){
            auto* host=link.host==none?nullptr:g.input[link.host];
            if(!host){result.state=expired?Delivery::Expired:Delivery::Missing;return false;}
            value=host->input;value.port=link.port;
            if(fallback)++track.costs.fallbacks;
        }
        selected={link.port,value.producer.origin,value.producer.generation,value.producer.version,sequence,fallback};
        return true;
    }
    void select(uint32_t i,bool current){
        auto& g=group;
        auto& task=g.tasks[i];
        if(!task.due)return;
        auto& track=*task.track;
        for(uint32_t j=0;j<track.values.size();++j)if(!bind(i,j,current)){
            task.due=false;
            if(!task.continuing)track.release();
            return;
        }
    }
    void run(uint32_t i,uint32_t& budget){
        auto& g=group;
        auto& d=g.definitions[i];
        auto& task=g.tasks[i];
        select(i,true);
        if(!task.due)return;
        auto& result=g.results[i];
        auto& track=*task.track;
        result.inputs=track.selected;
        bool progressive=d.config.trigger==Trigger::Progressive;
        if(progressive&&!task.continuing){
            track.frozen=result.sample;
            track.request=result.request;
        }
        auto ready=[&](const auto& v){return track.executor.inputReady(v);};
        if(!std::ranges::all_of(track.values,ready)||!std::ranges::all_of(track.scenes,ready)){
            result.state=Delivery::NotReady;
            if(!progressive)track.release();
            return;
        }
        if(progressive&&budget<*d.config.budgetUs){
            ++track.costs.deferred;
            result.state=Delivery::Deferred;
            return;
        }
        const bool omit=progressive&&d.config.finalReadback.value_or(false)&&track.iteration+1<*d.config.iterations;
        result.receipt=track.issue(result.sample,result.request,task.destination,
                                   omit?HostCopies::Omit:HostCopies::Requested);
        if(!result.receipt){
            ++track.costs.busy;
            result.state=Delivery::Busy;
            if(!progressive)track.release();
            return;
        }
        result.state=Delivery::Submitted;
        if(progressive)budget-=*d.config.budgetUs;
        result.last=!progressive||++track.iteration==*d.config.iterations;
        if(result.last)track.release();
    }
    std::span<const Decision> advance(const Pulse& pulse){
        writable();
        validate(group,pulse);
        poll();
        auto& g=group;
        auto& old=g.previous;
        const auto& t=pulse.sample;
        if(old.origin!=t.origin||old.epoch!=t.epoch)
            for(auto& task:g.tasks){
                task.track->clear();
                task.track->lastRequest=0;
            }
        old=t;
        auto budget=pulse.budgetUs;
        try{
            for(uint32_t i=0;i<g.tasks.size();++i){
                begin(i,pulse);select(i,false);
            }
            for(auto i:g.order)atPipeline(g.definitions[i].config.name,[&]{run(i,budget);});
        }catch(...){
            for(auto& task:g.tasks)if(!task.track->request)task.track->release();
            throw;
        }
        return g.results;
    }
};
struct Session::Prepared::Data {Group group;};
Session::Prepared Session::prepare(const std::filesystem::path& path){
    return prepare(core::Document::read(path));
}
Session::Prepared Session::prepare(core::Document&& document){
    auto data=std::make_shared<Prepared::Data>();
    data->group=State::prepare(std::move(document));
    return Prepared(std::move(data));
}
std::span<const std::string> Session::Prepared::units()const{return data_->group.units.labels;}
std::span<const std::string> Session::Prepared::events()const{return data_->group.events.labels;}
std::span<const std::string> Session::Prepared::sources()const{return data_->group.sources.labels;}
const Plan& Session::Prepared::plan(uint32_t i)const{return data_->group.definitions.at(i).program;}
wire::RenderTrigger Session::Prepared::trigger(uint32_t i)const{return data_->group.definitions.at(i).config.trigger;}
uint32_t Session::Prepared::minimumBudgetUs()const{
    uint32_t required{};
    for(const auto& d:data_->group.definitions)
        required=std::max(required,d.config.budgetUs.value_or(0));
    return required;
}
RayRequirements Session::Prepared::rayRequirements()const{
    RayRequirements r;
    for(auto& d:data_->group.definitions){
        auto requirements=d.program.rayRequirements();
        r.query|=requirements.query;
        r.trace|=requirements.trace;
        r.indirect|=requirements.indirect;
    }
    return r;
}
gpu::ImageFeatures Session::Prepared::imageFeatures()const{
    gpu::ImageFeatures result{};
    for(const auto& d:data_->group.definitions)result.include(d.program.imageFeatures());
    return result;
}
gpu::ArithmeticFeatures Session::Prepared::arithmeticFeatures()const{
    gpu::ArithmeticFeatures result{};
    for(const auto& d:data_->group.definitions)result.include(d.program.arithmeticFeatures());
    return result;
}
gpu::MeshFeatures Session::Prepared::meshRequirements()const{
    gpu::MeshFeatures result{};
    for(const auto& d:data_->group.definitions)result.include(d.program.meshRequirements());
    return result;
}
bool Session::Prepared::requiresSampledImageIndexing()const{
    return std::ranges::any_of(data_->group.definitions,[](auto& d){return d.program.requiresSampledImageIndexing();});
}
bool Session::Prepared::requiresAcceleration()const{
    return std::ranges::any_of(data_->group.definitions,[](auto& d){return !d.scenes.empty();});
}
std::vector<std::string> Session::Prepared::shaderModules()const{
    std::set<std::string> modules;
    for(const auto& d:data_->group.definitions)
        for(const auto& item:d.program.data_->programs)modules.insert(item.first);
    return {modules.begin(),modules.end()};
}
bool Session::Prepared::terminal(uint32_t unit,uint32_t output)const{
    auto& defs=data_->group.definitions;
    auto& d=defs.at(unit);
    if(d.config.trigger!=Trigger::Display||d.program.description().outputs.at(output).readback)return false;
    for(auto& other:defs)for(auto& link:other.ports)
        if(link.peer==unit&&link.output==output)return false;
    return true;
}
Session::Prepared Session::Prepared::targets(std::span<const BindingTarget> bindings)const{
    auto candidate=std::make_shared<Data>(*data_);
    auto& group=candidate->group;
    for(auto& d:group.definitions)d.surface.reset();
    for(auto& binding:bindings){
        auto i=group.units.requireId(binding.unit);
        auto& d=group.definitions[i];
        require(!d.surface&&d.config.trigger==Trigger::Display,"Duplicate or non-display surface");
        auto& output=d.program.description().outputs.at(binding.surface.output);
        require(!output.readback,"Surface cannot replace a host export");
        for(auto& other:group.definitions)for(auto& link:other.ports)
            require(link.peer!=i||link.output!=binding.surface.output,"Surface is still used by "+other.config.name);
        d.surface=binding.surface;
    }
    return Prepared(std::move(candidate));
}
void Session::check(const std::filesystem::path& path){prepare(path);}
Session::Session(Device& device,const std::filesystem::path& path,uint32_t capacity):
    state_(std::make_unique<State>(device,capacity)){replace(path);}
Session::Session(Device& device,const Prepared& program,uint32_t capacity):
    state_(std::make_unique<State>(device,capacity)){replace(program);}
Session::~Session()=default;
void Session::replace(const Prepared& program){
    auto candidate=program.data_->group;
    candidate.owner=freshSourceId();
    state_->install(std::move(candidate));
}
void Session::replace(const std::filesystem::path& path){state_->install(State::prepare(core::Document::read(path)));}
bool Session::stage(const Prepared& program,const Review& review){
    require(bool(review),"Candidate review is required");
    auto candidate=program.data_->group;
    candidate.owner=freshSourceId();
    return state_->install(std::move(candidate),review);
}
Connections Session::connections()const{return State::names(state_->group);}
Unit Connections::unit(std::string_view name)const{return {owner_,lookup(units_,name)};}
std::optional<Unit> Connections::retained(Unit u)const{
    require(u.owner==owner_&&u.index<units_.size(),"Stale renderer session binding");
    if(retained_.empty()||retained_[u.index]==none)return {};
    return Unit{previous_,retained_[u.index]};
}
Event Connections::event(std::string_view name)const{return {owner_,lookup(events_,name)};}
Source Connections::source(std::string_view name)const{return {owner_,lookup(sources_,name)};}
Unit Session::unit(std::string_view name)const{return connections().unit(name);}
std::span<const std::string> Session::events()const{return state_->group.events.labels;}
uint64_t Session::installation()const{return state_->group.owner;}
Event Session::event(std::string_view name)const{return connections().event(name);}
Source Session::source(std::string_view name)const{return connections().source(name);}
const Plan& Session::plan(Unit u)const{
    auto& g=state_->group;return g.definitions[g.id(u)].program;
}
std::span<const Decision> Session::advance(const Pulse& pulse){return state_->advance(pulse);}
const Decision& Session::decision(Unit u)const{
    auto& g=state_->group;return g.results[g.id(u)];
}
bool Session::cancel(Unit u,uint64_t request){
    state_->writable();
    auto& t=state_->group.track(u);
    if(!request||t.request!=request)return false;
    ++t.costs.cancelled;
    t.release();
    return true;
}
void Session::pause(Unit u,bool paused){state_->writable();state_->group.track(u).paused=paused;}
void Session::invalidate(Unit u){state_->writable();auto& g=state_->group;g.invalidate(g.id(u));}
void Session::poll(){state_->poll();}
void Session::resetHistory(Unit u,std::string_view instance,std::string_view view){
    state_->writable();
    state_->group.track(u).executor.resetHistory(instance,view);
}
bool Session::ready(Unit u,Receipt r){return state_->group.track(u).executor.ready(r);}
std::optional<std::span<const std::byte>> Session::read(Unit u,Receipt r,uint32_t output){
    return state_->group.track(u).executor.read(r,output);
}
Input Session::publish(Unit u,Receipt r,uint32_t output,uint32_t port,Select select)const{
    return state_->group.track(u).executor.publish(r,output,port,select);
}
void Session::enableTiming(){
    state_->writable();
    for(auto& task:state_->group.tasks)task.track->executor.enableTiming();
    state_->timed=true;
}
std::optional<double> Session::gpuMilliseconds(Unit u,Receipt r){
    return state_->group.track(u).executor.gpuMilliseconds(r);
}
uint32_t Session::timedStepCount(Unit u)const{return state_->group.track(u).executor.timedStepCount();}
bool Session::stepMilliseconds(Unit u,Receipt r,std::span<double> values){
    return state_->group.track(u).executor.stepMilliseconds(r,values);
}
std::string Session::inspection(Unit u,Receipt r)const{return state_->group.track(u).executor.inspection(r);}
SessionCosts Session::costs(Unit u)const{
    auto& track=state_->group.track(u);
    auto c=track.costs;
    c.executor=track.executor.costs();
    return c;
}
} // namespace studio::render
