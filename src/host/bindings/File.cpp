#include "Stream.hpp"
#include "Images.hpp"
#include "assets/Inputs.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "core/Document.hpp"
#include "renderer/Table.hpp"
#include "physics/Physics.hpp"
#include "runtime/Views.hpp"
#include <algorithm>
#include <ostream>
#include <tuple>

namespace studio::host::bindings {
const render::Plan& Registry::plan(std::string_view unit)const{
    auto names=program.units();
    auto found=std::ranges::find(names,unit);
    ensure(found!=names.end(),"Unknown Renderer binding unit "+std::string(unit));
    return program.plan(uint32_t(found-names.begin()));
}
std::filesystem::path Registry::asset(const std::filesystem::path& path){
    namespace fs=std::filesystem;
    ensure(!path.empty()&&!path.has_root_path()&&path.native().find(L'\0')==path.native().npos,
           "Expected a path relative to the bindings file");
    auto requested=root/path;
    if(readerInputs)readerInputs->add(requested,assets::inspect(requested));
    auto resolved=fs::canonical(requested);
    ensure(fs::is_regular_file(resolved),"Not a bound input file "+pathText(resolved));
    sources.dependencies.push_back(resolved);
    return resolved;
}
size_t Registry::slot(const std::string& unit,const std::string& port){
    sources.inputs.push_back(unit+"/"+port);
    return sources.inputs.size()-1-first;
}
void Costs::write(std::ostream& os)const{
    auto table=[&](const char* label,const Tables& c){
        os<<' '<<label<<"_publications="<<c.uploads<<' '<<label<<"_hits="<<c.hits
          <<' '<<label<<"_bytes="<<c.bytes<<' '<<label<<"_compared="<<c.compared
          <<' '<<label<<"_ranges="<<c.ranges<<' '<<label<<"_pages="<<c.pages;
    };
    table("recording",recordings);table("column",columns);table("headset",headsets);
    os<<" runtime_ticks="<<ticks<<" actor_samples="<<actorSamples<<" geometry_bytes="<<geometryBytes
      <<" map_bytes="<<mapBytes<<" palette_bytes="<<paletteBytes<<" morph_bytes="<<morphBytes
      <<" uniform_bytes="<<uniformBytes<<" solver_ticks="<<solves<<" pose_bindings="<<poses
      <<" pose_bytes="<<boundBytes<<" solver_bridge_upload="<<feedback.bytes<<" solver_leases="<<leases
      <<" surface_bindings="<<surfaceBindings<<" surface_bytes="<<surfaceBytes
      <<" feedback_batches="<<feedbackBatches<<" feedback_rows="<<feedbackRows
      <<" feedback_hits="<<feedback.hits<<" feedback_compared="<<feedback.compared
      <<" feedback_ranges="<<feedback.ranges<<" feedback_pages="<<feedback.pages;
    if(casts.installs)
        os<<" cast_replacements="<<casts.installs<<" cast_samples="<<casts.samples
          <<" cast_changed_geometry="<<casts.geometry<<" cast_changed_maps="<<casts.maps
          <<" cast_retained_geometry="<<casts.sharedGeometry<<" cast_retained_maps="<<casts.sharedMaps;
}

namespace {
// A record table is sampled with a zero-order hold. A static sample has one
// publication for the lifetime of the reader, including after window resize.
class Recording final:public Stream {
    size_t slot;
    render::Plan plan;
    wire::RendererTable track;
    size_t current{};
    render::Revision published{};
    uint64_t hits{};
    std::optional<render::Table> rows;
public:
    Recording(Registry& r,wire::RendererTable source)
        :slot(r.slot(source.unit,source.port)),plan(r.plan(source.unit)),track(std::move(source)){
        const auto capacity=render::Table::recordCapacity(plan,track.port,track.stride);
        ensure(track.samples.front().t==0,"Missing initial table sample "+track.port);
        double last=-1;
        for(const auto& sample:track.samples){
            ensure(sample.t>last,"Unordered table samples "+track.port);
            ensure(sample.words.size()*sizeof(uint32_t)==size_t(track.stride)*capacity,
                   "Wrong table sample size "+track.port);
            last=sample.t;
        }
    }
    void activate(Device& device)override{rows.emplace(device,plan,track.port,track.stride);}
    void measure(Costs& c)const override{c.recordings.add(rows->costs());c.recordings.hits+=hits;}
    void publish(Frame out,const render::Sample& time,const StereoView*)override{
        while(current+1<track.samples.size()&&track.samples[current+1].t<=time.seconds)++current;
        const render::Revision version{time.epoch,current+1};
        if(version==published){++hits;return;}
        auto page=rows->write(version,std::as_bytes(std::span(track.samples[current].words)));
        if(!page)throw std::runtime_error("No free recording page "+track.port);
        out[slot].input=std::move(page->records);
        published=version;
    }
};

// Standard Camera rows from the same OpenXR locate that governs this frame.
// GLM stores columns. Slang's public Projection stores four explicit rows.
class Headset final:public Stream {
    struct Camera {glm::mat4 current,previous;glm::vec4 position;};
    static_assert(sizeof(Camera)==144);
    size_t slot;
    render::Plan plan;
    wire::RendererHeadset views;
    std::optional<render::Table> rows;
    std::array<Camera,2> sample{};
    bool first=true;
public:
    Headset(Registry& r,wire::RendererHeadset source)
        :slot(r.slot(source.unit,source.port)),plan(r.plan(source.unit)),views(std::move(source)){
        ensure(r.schedule.xr,"A headset camera binding requires XR");
        ensure(render::Table::recordCapacity(plan,views.port,sizeof(Camera))==views.order.size(),
               "Wrong headset view count "+views.port);
        ensure(std::ranges::all_of(views.order,[](auto i){return i<2;})&&
               (views.order.size()==1||views.order[0]!=views.order[1]),"Invalid headset view order");
    }
    void activate(Device& device)override{rows.emplace(device,plan,views.port,uint32_t(sizeof(Camera)));}
    void measure(Costs& c)const override{c.headsets.add(rows->costs());}
    void publish(Frame out,const render::Sample& time,const StereoView* eyes)override{
        ensure(eyes&&time.predictedNs,"Missing predicted headset pose");
        for(size_t i=0;i<views.order.size();++i){
            const auto index=views.order[i];
            auto& v=sample[i];
            const auto projection=glm::transpose(eyes->vp[index]);
            v.previous=first?projection:v.current;
            v.current=projection;
            v.position={eyes->eye[index],1};
        }
        first=false;
        auto page=rows->write({time.epoch,time.sequence},std::as_bytes(std::span(sample).first(views.order.size())));
        ensure(page.has_value(),"No free headset page");
        out[slot].input=std::move(page->records);
    }
};

class FileSources final:public RenderSources {
    struct Slot {
        size_t first,count;
        std::shared_ptr<Stream> reader;
    };
    // Only a watched launch needs either a content signature or a link to
    // a live reader. A metadata stamp by itself cannot authorize reuse.
    struct Signature {
        assets::Digest spec{};
        std::vector<assets::Digest> files;
        std::vector<wire::RenderResource> ports;
        bool operator==(const Signature&)const=default;
    };
    struct Link {
        Signature signature;
        std::string group;
        size_t borrowed=SIZE_MAX;
        render::Sample sampled{};
    };
    const PhysicsProvider* origin{};
    std::shared_ptr<PhysicsProvider> domain;
    std::vector<Slot> streams;
    std::vector<Link> links;
    std::unique_ptr<Images> images;
    FileSources* previous{};
    // The leases in values must retire before the owning publishers.
    std::vector<render::HostValue> values;
    Frame span(const Slot& s){return Frame(values).subspan(s.first,s.count);}
public:
    FileSources(const render::Session::Prepared& program,const SourceSchedule& schedule,
                const std::filesystem::path& file,assets::WatchList* readerInputs){
        auto spec=core::Document::read(file).root().get<wire::RendererBindings>();
        dependencies.push_back(std::filesystem::canonical(file));
        Registry registry{program,schedule,dependencies.front().parent_path(),*this,readerInputs};
        auto add=[&](const auto& description,auto make){
            auto start=dependencies.size();
            registry.first=inputs.size();
            Signature id;
            if(schedule.watching){
                auto bytes=nlohmann::json(description).dump();
                id.spec=assets::digest(std::as_bytes(std::span(bytes)));
            }
            auto reader=make();
            auto count=inputs.size()-registry.first;
            streams.push_back({registry.first,count,std::move(reader)});
            if(!schedule.watching)return;
            assets::Inputs used;
            for(size_t i=start;i<dependencies.size();++i){
                if(std::find(dependencies.begin()+start,dependencies.begin()+i,dependencies[i])==
                   dependencies.begin()+i)used.read(dependencies[i],SIZE_MAX);
            }
            for(auto& f:used.files())id.files.push_back(f.content);
            for(size_t i=registry.first;i<inputs.size();++i){
                std::string_view key=inputs[i];
                auto split=key.find('/');
                const auto& graph=registry.plan(key.substr(0,split));
                id.ports.push_back(graph.description().resources.at(graph.input(key.substr(split+1))));
            }
            links.push_back({std::move(id)});
        };
        // Resolve joint and morph ownership before any table is consumed.
        if(spec.casts)for(auto& c:*spec.casts){
            add(c,[&]{return cast(registry,c,spec);});
            if(schedule.watching)links.back().group=c.unit+"/"+c.prefix;
        }
        if(spec.tables)for(auto& t:*spec.tables)add(t,[&]{return std::make_unique<Recording>(registry,std::move(t));});
        if(spec.headset)for(auto& p:*spec.headset)add(p,[&]{return std::make_unique<Headset>(registry,std::move(p));});
        origin=schedule.solver;
        if(spec.physics)domain=origin?std::make_shared<PhysicsProvider>(*origin):std::make_shared<PhysicsProvider>();
        if(spec.physics&&spec.physics->feedback){
            ensure(spec.runtime.has_value(),"Solver feedback requires a Runtime");
            for(const auto& column:spec.runtime->columns)
                ensure(column.column!="solverFeedback","Reserved solverFeedback column");
            // The solver is the only writer of its ECS column. Reuse or replace
            // it with that exact Host, never the matching half of an old pair.
            add(std::tie(*spec.runtime,*spec.physics),[&]{
                auto rows=runtimeRows(registry,std::move(*spec.runtime));
                return physics(registry,domain,std::move(*spec.physics),std::move(rows));
            });
            usesPhysics=true;
        }else{
            if(spec.runtime){
                ensure(!spec.runtime->columns.empty(),"Runtime requires a column or solver feedback");
                add(*spec.runtime,[&]{return runtimeRows(registry,std::move(*spec.runtime));});
            }
            if(spec.physics){
                add(*spec.physics,[&]{return physics(registry,domain,std::move(*spec.physics));});
                usesPhysics=true;
            }
        }
        if(spec.images){
            registry.first=0;
            images=std::make_unique<Images>(registry,*spec.images);
        }
        ensure(!streams.empty()||images,"Empty Renderer bindings");
        values.resize(inputs.size());
    }
    void activate(Device& d)override{
        for(auto& item:streams)item.reader->activate(d);
        if(images)images->activate(d);
    }
    size_t replace(Device& d,FileSources& old){
        ensure(links.size()==streams.size()&&old.links.size()==old.streams.size(),"Unwatched Renderer inputs");
        ensure(origin==old.origin,"Cannot replace a Renderer input from another solver provider");
        // PhysicsProvider keeps a weak SDK reference. Carry the registration
        // across replacements, including a temporarily disconnected source.
        // Existing read leases keep their world alive. Only an active
        // candidate calls acquire(), and it always owns a distinct world.
        if(old.domain){
            if(domain)*domain=*old.domain;
            else domain=old.domain;
        }
        previous=&old;
        size_t retained=0;
        for(size_t i=0;i<streams.size();++i){
            auto& slot=streams[i];
            auto& link=links[i];
            auto found=std::ranges::find(old.links,link.signature,&Link::signature);
            if(found==old.links.end()){
                auto previousGroup=link.group.empty()?old.links.end():std::ranges::find(old.links,link.group,&Link::group);
                if(previousGroup==old.links.end())slot.reader->activate(d);
                else slot.reader->replace(d,*old.streams[previousGroup-old.links.begin()].reader);
            }else{
                link.borrowed=found-old.links.begin();
                slot.reader=old.streams[link.borrowed].reader;
                ++retained;
            }
        }
        if(images)retained+=images->activate(d,old.images.get());
        return retained;
    }
    void reconnect(const render::Connections& s)override{
        for(size_t i=0;i<inputs.size();++i)values[i].source=s.source(inputs[i]);
    }
    Publications sample(const render::Sample& time,const StereoView* eyes)override{
        if(links.empty()){
            for(auto& item:streams)item.reader->publish(span(item),time,eyes);
        }else{
            // Changed publishers run first. A retained publication is written
            // once, under its old keys, then reused for the candidate trial.
            // If review fails, fallback to the old graph skips those readers.
            auto* old=std::exchange(previous,nullptr);
            for(size_t i=0;i<streams.size();++i){
                auto& link=links[i];
                auto& item=streams[i];
                if((old&&link.borrowed!=SIZE_MAX)||link.sampled==time)continue;
                item.reader->publish(span(item),time,eyes);
                link.sampled=time;
            }
            if(old)for(size_t i=0;i<streams.size();++i){
                auto index=links[i].borrowed;
                if(index==SIZE_MAX)continue;
                auto& from=old->streams[index];
                auto src=old->span(from);
                auto dst=span(streams[i]);
                if(old->links[index].sampled!=time){
                    from.reader->publish(src,time,eyes);
                    old->links[index].sampled=time;
                }
                for(size_t n=0;n<dst.size();++n)dst[n].input=src[n].input;
                links[i].sampled=time;
            }
        }
        if(images)images->sample(values,time);
        return {values};
    }
    void report(std::ostream& os)const override{
        Costs costs;
        for(auto& item:streams)item.reader->measure(costs);
        costs.write(os);
        if(images)images->report(os);
    }
};
}
size_t activateReplacement(Device& d,RenderSources& candidate,RenderSources& previous){
    return dynamic_cast<FileSources&>(candidate).replace(d,dynamic_cast<FileSources&>(previous));
}
std::unique_ptr<RenderSources> prepare(const render::Session::Prepared& program,const SourceSchedule& schedule,
                                       const std::filesystem::path& file,assets::WatchList* readerInputs){
    return std::make_unique<FileSources>(program,schedule,file,readerInputs);
}
} // namespace studio::host::bindings
