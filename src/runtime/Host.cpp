#include "Host.hpp"
#include "entities/Column.hpp"
#include "contracts/generated/RuntimeIRJson.hpp"
#include "core/Document.hpp"
#include <map>
#include <set>

namespace studio::runtime {
namespace {
void require(bool ok,const char* why){
    if(!ok)throw std::invalid_argument(why);
}
void identifier(std::string_view name){
    require(native::Catalog::identifier(name),"Invalid Runtime identifier");
}
struct RuntimeLimits : core::DocumentLimits {
    static constexpr size_t levels=5;
    static constexpr auto tooDeep="Unexpected nesting in Runtime IR";
    static constexpr auto duplicate="Duplicate property in Runtime IR";
    bool inColumns=false,values=false;
    void open(size_t depth,bool object)const{
        if(object)require(depth==0||depth==2,"Unexpected Runtime object");
        else require(depth==1||(depth==3&&inColumns&&values),"Unexpected Runtime array");
    }
    void key(size_t depth,std::string_view name){
        if(depth==1)inColumns=name=="columns";
        if(depth==3)values=name=="owners"||name=="words";
    }
};
wire::RuntimeIR decode(const std::filesystem::path& path){
    auto bytes=core::Document::readSource(path,64u*1024*1024);
    return core::Document::decode<wire::RuntimeIR,RuntimeLimits>(bytes);
}

// A C++ caller can also submit an in-memory plan. Validate before touching the
// loader, including duplicate identifiers and all bindings used by this plan.
std::vector<std::filesystem::path> resolve(const wire::RuntimeIR& plan,std::span<const Module> allowed){
    require(plan.format=="studio-runtime"&&plan.version==wire::RuntimeIRVersion,"Unsupported Runtime IR");
    require(plan.fixedHz>0&&plan.fixedHz<=480,"Invalid Runtime fixedHz");
    require(plan.entities.size()<=plan.max_entities&&plan.modules.size()<=plan.max_modules&&
            plan.events.size()<=plan.max_events,"Runtime declaration count exceeded");
    std::set<std::pair<std::string_view,std::string_view>> entities;
    for(auto& entry:plan.entities){
        identifier(entry.space);
        identifier(entry.name);
        require(entry.space!="native","Reserved Runtime namespace");
        require(entities.emplace(entry.space,entry.name).second,"Duplicate Runtime entity");
    }
    if(plan.columns){
        require(plan.columns->size()<=plan.max_columns,"Too many Runtime columns");
        std::set<std::string_view> columns;
        uint64_t capacity=0;
        for(auto& c:*plan.columns){
            identifier(c.name);identifier(c.layout);
            require(columns.insert(c.name).second,"Duplicate Runtime column");
            require(c.stride&&c.stride%4==0&&c.stride<=16384&&c.capacity&&c.capacity<=1048576&&
                c.owners.size()<=c.capacity&&c.owners.size()<=c.max_owners&&c.words.size()<=c.max_words&&
                c.words.size()==c.owners.size()*(c.stride/4),"Invalid Runtime column layout");
            capacity+=uint64_t(c.stride)*c.capacity;
            require(capacity<=(1ull<<30),"Runtime column storage exceeds 1 GiB");
            std::set<uint32_t> seen;
            for(auto owner:c.owners)
                require(owner<plan.entities.size()&&seen.insert(owner).second,"Invalid or duplicate component owner");
        }
    }
    std::set<std::string_view> events;
    for(auto& event:plan.events){
        identifier(event);
        require(events.insert(event).second,"Duplicate Runtime event");
    }
    std::map<std::string_view,const std::filesystem::path*> catalog;
    for(auto& binding:allowed){
        identifier(binding.name);
        require(catalog.emplace(binding.name,&binding.library).second,"Duplicate host module binding");
    }
    std::vector<std::filesystem::path> paths;
    std::set<std::string_view> selected;
    for(auto& alias:plan.modules){
        identifier(alias);
        require(selected.insert(alias).second,"Duplicate Runtime module");
        auto it=catalog.find(alias);
        if(it==catalog.end())throw std::invalid_argument("Unbound Runtime module "+alias);
        const auto& path=*it->second;
        if(!path.is_absolute()||!std::filesystem::is_regular_file(path))
            throw std::invalid_argument("Invalid library for Runtime module "+alias);
        paths.push_back(path);
    }
    return paths;
}
} // namespace

struct Host::State {
    entities::Registry registry;
    native::Runtime systems;
    resources::Version version;
    struct Binding {
        std::string name,layout;
        entities::Column* column;
    };
    std::vector<Binding> columns;
    std::vector<std::string> names;
    entities::Column& checked(Column key)const{
        require(key.world==version.world&&key.index<columns.size(),"Stale Runtime column");
        return *columns[key.index].column;
    }
    const uint32_t rate;
    State(const wire::RuntimeIR& plan,std::span<const std::filesystem::path> paths,uint64_t epoch,bool replay)
        :systems(paths),version{registry.world(),epoch,0},rate(plan.fixedHz){
        for(auto& entity:plan.entities)registry.create(entity.space,entity.name);
        if(plan.columns)for(const auto& c:*plan.columns){
            auto& table=registry.column(c.name,c.layout,c.stride,c.capacity);
            for(size_t i=0;i<c.owners.size();++i){
                auto& owner=plan.entities[c.owners[i]];
                table.put(registry.find(owner.space,owner.name),c.words.data()+i*(c.stride/4));
            }
            columns.push_back({c.name,c.layout,&table});
        }
        names=plan.events;
        std::vector<std::string_view> events(names.begin(),names.end());
        auto subscription=systems.listen(events);
        systems.activate(systems.stage(registry,epoch,rate,replay));
        require(systems.subscribe(std::move(subscription)),"Failed to activate Runtime subscription");
    }
};

struct Host::Access {
    Host& host;
    explicit Access(Host& h):host(h){host.checkOwner();host.busy=true;}
    ~Access(){host.busy=false;}
};

Host::Host():owner(std::this_thread::get_id()){}
Host::~Host()=default;
void Host::checkOwner()const{
    if(owner!=std::this_thread::get_id()||busy)throw std::logic_error("Invalid Runtime owner or reentrant call");
}
Host::State& Host::current()const{
    checkOwner();
    if(!active)throw std::logic_error("No active Runtime world");
    return *active;
}
native::Runtime& Host::systems()const{return current().systems;}
resources::Version Host::version()const{return current().version;}
uint32_t Host::fixedHz()const{return current().rate;}
double Host::seconds()const{
    const auto& w=current();
    return double(w.version.sequence)/w.rate;
}
std::span<const std::string> Host::events()const{return current().names;}
void Host::load(const std::filesystem::path& path,std::span<const Module> allowed,bool replay){
    checkOwner();
    install(decode(path),allowed,replay);
}
void Host::install(const wire::RuntimeIR& plan,std::span<const Module> allowed,bool replay){
    Access guard(*this);
    require(generation!=UINT64_MAX,"Runtime generation exhausted");
    auto paths=resolve(plan,allowed);
    auto next=std::make_unique<State>(plan,paths,generation+1,replay);
    active.swap(next);
    ++generation;
}
entities::Handle Host::entity(std::string_view space,std::string_view name)const{
    return current().registry.find(space,name);
}
entities::Handle Host::create(std::string_view space,std::string_view name){
    identifier(space);identifier(name);
    require(space!="native","Reserved Runtime namespace");
    return current().registry.create(space,name);
}
bool Host::alive(entities::Handle h)const{return current().registry.alive(h);}
bool Host::destroy(entities::Handle h){
    auto& db=current().registry;
    if(!db.alive(h))return false;
    require(db.name(h).first!="native","Native module owns this entity");
    return db.destroy(h);
}
Column Host::column(std::string_view name,std::string_view layout,uint32_t stride,uint32_t capacity)const{
    auto& s=current();
    for(uint32_t i=0;i<s.columns.size();++i){
        const auto& c=s.columns[i];
        if(c.name!=name)continue;
        require(c.layout==layout&&c.column->stride()==stride&&c.column->capacity()==capacity,"Column schema mismatch");
        return {s.version.world,i};
    }
    throw std::invalid_argument("Missing Runtime column "+std::string(name));
}
resources::RecordView Host::records(Column key)const{
    auto& s=current();auto& c=s.checked(key);
    require(c.revision()!=UINT64_MAX,"Runtime column revision exhausted");
    resources::Rows rows{0,c.stride(),c.count()};
    return {key.index,{s.version.world,s.version.generation,c.revision()+1},rows,
            {static_cast<const std::byte*>(c.data()),size_t(rows.bytes())}};
}
std::span<const entities::Handle> Host::owners(Column key)const{
    return current().checked(key).entities();
}
void Host::put(Column key,entities::Handle h,std::span<const std::byte> bytes){
    auto& c=current().checked(key);
    require(bytes.size()==c.stride(),"Wrong component byte count");
    c.put(h,bytes.data());
}
bool Host::remove(Column key,entities::Handle h){return current().checked(key).remove(h);}
Input Host::input(std::string_view name,std::string_view format,uint32_t stride)const{
    auto& world=current();
    auto& plan=world.systems.catalog();
    auto id=plan.find(name);
    if(id==UINT32_MAX)throw std::invalid_argument("Unknown Runtime input "+std::string(name));
    auto& port=*plan.streams[id].type;
    if(!(port.flags&STUDIO_ACCEPT)||format!=port.format||stride!=port.stride)
        throw std::invalid_argument("Incompatible Runtime input "+std::string(name));
    return {world.version.world,id};
}
uint32_t Host::pending(Input input)const{
    auto& world=current();
    auto& streams=world.systems.catalog().streams;
    require(world.version.world==input.world&&input.channel<streams.size(),"Stale Runtime input");
    return world.systems.exchange().read(input.channel).count;
}
bool Host::post(Input input,std::span<const std::byte> rows,std::span<const StudioMark> marks,int64_t timestampNs){
    auto& world=current();
    auto& streams=world.systems.catalog().streams;
    if(world.version.world!=input.world||input.channel>=streams.size())return false;
    auto& channel=*streams[input.channel].type;
    if(!(channel.flags&STUDIO_ACCEPT)||marks.empty()||marks.size()>channel.capacity||
       rows.size()!=marks.size()*channel.stride)return false;
    return world.systems.exchange().post(input.channel,
        {rows.data(),marks.data(),nullptr,uint32_t(marks.size()),channel.stride,0,timestampNs});
}
Step Host::step(){
    auto& world=current();
    Access guard(*this);
    auto& version=world.version;
    require(version.sequence!=UINT64_MAX,"Runtime clock exhausted");
    const uint64_t tick=++version.sequence;
    const double at=double(tick)/world.rate;
    const native::Sample sample{version,tick,{tick,at,false,false}};
    // The catalog already compiled the read/write order with jobs::Plan.
    // Use that order and the same ECS owner as the interactive application.
    for(auto id:world.systems.before())world.systems.invoke(id,sample);
    world.systems.dispatch(sample);
    return {version,at,world.systems.pulses(tick)};
}
std::span<const resources::RecordSource> Host::sources()const{
    return current().systems.sources();
}
resources::Records Host::capture(resources::Version version,std::span<const uint32_t> selection){
    auto& world=current();
    require(version&&world.version==version,"Stale Runtime capture");
    return world.systems.capture(selection,version.world,version.generation,version.sequence);
}
native::Counters Host::close(){
    Access guard(*this);
    if(!active)return {};
    auto counters=active->systems.finish();
    active.reset();
    return counters;
}
} // namespace studio::runtime
