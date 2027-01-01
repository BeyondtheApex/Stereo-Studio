#include "Runtime.hpp"
#include "../entities/Registry.hpp"
#include "../TimeDomain.hpp"

#include <Windows.h>
#include <bit>
#include <system_error>
#include <rigtorp/SPSCQueue.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ostream>
#include <semaphore>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

namespace studio::native {
namespace {
using Timer=std::chrono::steady_clock;
using Library=std::unique_ptr<std::remove_pointer_t<HMODULE>,decltype(&FreeLibrary)>;
constexpr uint32_t maxSystems=256,capacity=4;
static_assert(sizeof(void*)==8);
struct Registration {uint32_t index;};

void check(bool ok,const char* reason){
    if(!ok)throw std::invalid_argument(reason);
}
struct Libraries {
    std::vector<Library> keep;
    std::vector<const StudioSystem*> entries;
    std::vector<StudioObject> objects;
    std::vector<uint64_t> schemas;
    Libraries(std::span<const std::filesystem::path> paths,uint64_t schema){
        std::set<std::pair<std::string_view,std::string_view>> names;
        for(const auto& path:paths){
            check(path.is_absolute()&&std::filesystem::is_regular_file(path),"Expected absolute native module path");
            const auto full=std::filesystem::canonical(path);
            Library lib(LoadLibraryExW(full.c_str(),nullptr,
                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS),FreeLibrary);
            if(!lib)throw std::system_error(int(GetLastError()),std::system_category(),"Cannot load native module");
            auto query=std::bit_cast<StudioQuery>(GetProcAddress(lib.get(),"studio_module_v2"));
            check(query,"Missing studio_module_v2");
            auto* module=query(STUDIO_ABI,STUDIO_FEATURES);
            check(module&&module->abi==STUDIO_ABI&&module->bytes==sizeof(StudioModule)&&
                  module->systemBytes==sizeof(StudioSystem)&&(!module->dataId||module->dataId==schema),
                  "Incompatible native ABI or data schema");
            constexpr StudioLayout layout=STUDIO_LAYOUT;
            check(!std::memcmp(&module->layout,&layout,sizeof(layout)),"Incompatible native record layout");
            check(module->systems&&module->count&&module->count<=maxSystems-entries.size(),"Invalid system count");
            check((!module->objectCount||module->objects)&&module->objectCount<=65536-objects.size(),
                  "Invalid module entity table");
            for(auto& o:std::span(module->objects,module->objectCount)){
                check(Catalog::identifier(o.scope)&&Catalog::identifier(o.name)&&std::string_view(o.scope)!="native"&&
                      names.emplace(o.scope,o.name).second,"Invalid, reserved or duplicate module entity");
                objects.push_back(o);
            }
            schemas.insert(schemas.end(),module->count,module->dataId);
            keep.push_back(std::move(lib));
            for(const auto& item:std::span(module->systems,module->count))entries.push_back(&item);
        }
    }
};

StudioEntity STUDIO_CALL resolve(const void* context,const char* scope,const char* name)noexcept{
    if(!context||!scope||!name)return {};
    try{return static_cast<const entities::Registry*>(context)->find(scope,name);}
    catch(...){return {};}
}
struct Instance {
    const StudioSystem& system;
    StudioWorld binding;
    void* state;
    std::atomic_bool revoked{},fault{},closing{};
    PeriodicClock clock;
    Instance(const StudioSystem& entry,const StudioStart& start)
        :system(entry),binding(start.identity),state(entry.begin(&start)){
        if(!state)throw std::runtime_error(std::string("Native activation rejected by ")+entry.name);
    }
    ~Instance(){system.end(state);}
    entities::Handle handle()const noexcept{return {binding.world,binding.entity};}
    static uint32_t STUDIO_CALL cancelled(const void* context){
        auto& s=*static_cast<const Instance*>(context);
        return s.revoked.load(std::memory_order_acquire)||s.closing.load(std::memory_order_acquire);
    }
};

// Each background reader owns bounded storage derived from its actual
// subscriptions. Copy only active rows and their declared metadata.
struct alignas(16) Block {std::byte bytes[16];};
size_t roundUp(size_t size){return (size+15)&~size_t(15);}
struct Page {
    std::vector<Block> storage;
    std::vector<StudioPort> ports;
    size_t used{};
    void initialize(const StudioSystem& spec,size_t bytes){
        ports.resize(spec.count);
        storage.resize((bytes+15)/16);
    }
    size_t capture(StudioBatch& batch){
        used=0;
        size_t total=0;
        auto clone=[&](const void* data,size_t bytes)->const void*{
            if(!data||!bytes)return nullptr;
            if(bytes>storage.size()*16-used)throw std::logic_error("Invalid host snapshot size");
            auto* dst=std::as_writable_bytes(std::span(storage)).data()+used;
            std::memcpy(dst,data,bytes);
            used+=roundUp(bytes);
            total+=bytes;
            return dst;
        };
        auto copy=[&](StudioRows src){
            src.data=clone(src.data,size_t(src.stride)*src.count);
            src.marks=static_cast<const StudioMark*>(clone(src.marks,sizeof(StudioMark)*src.count));
            src.entities=static_cast<const StudioEntity*>(clone(src.entities,sizeof(StudioEntity)*src.count));
            return src;
        };
        for(size_t i=0;i<ports.size();++i){
            auto& source=batch.ports[i];
            ports[i]={copy(source.read),copy(source.changes),{}};
        }
        batch.ports=ports.data();
        return total;
    }
};
struct Packet {
    std::shared_ptr<Instance> instance;
    Timer::time_point start;
    StudioBatch batch;
    Packet(const std::shared_ptr<Instance>& owner,StudioBatch view,Page& page,uint64_t& bytes)
        :instance(owner),start(Timer::now()),batch(view){bytes+=page.capture(batch);}
};
struct Queue {
    rigtorp::SPSCQueue<Packet> packets{capacity};
    std::array<Page,capacity+1> pages;
    uint32_t index{};
    alignas(64) uint64_t delivered{},retired{},cancelled{},failed{},peakQueueNs{},peakWorkNs{};
    explicit Queue(const System& system,const Catalog& catalog,Counters& stats){
        size_t bytes=0;
        for(auto route:system.ports){
            auto& stream=catalog.streams[route.channel];
            auto& c=*stream.type;
            size_t payload=roundUp(size_t(c.stride)*c.capacity);
            bytes+=payload;
            if(c.kind==STUDIO_COMPONENT){
                bytes+=roundUp(sizeof(StudioEntity)*c.capacity);
                if(route.access&STUDIO_WATCH)bytes+=payload+roundUp(sizeof(StudioMark)*c.capacity);
            }else if(c.kind!=STUDIO_RESOURCE&&stream.service==UINT32_MAX)
                bytes+=roundUp(sizeof(StudioMark)*c.capacity);
        }
        stats.reservedBytes+=(bytes+sizeof(Packet)+system.ports.size()*sizeof(StudioPort))*pages.size();
        check(stats.reservedBytes<=(128ull<<20),"Excessive native background packet budget");
        for(auto& page:pages)page.initialize(*system.entry,bytes);
    }
    bool send(const std::shared_ptr<Instance>& owner,StudioBatch batch,Counters& counters){
        if(!packets.try_emplace(owner,batch,pages[index],counters.copiedBytes))return false;
        index=(index+1)%pages.size();
        return true;
    }
    void consume(Packet& packet){
        const auto now=Timer::now();
        const auto ns=[](auto d){return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count());};
        peakQueueNs=std::max(peakQueueNs,ns(now-packet.start));
        auto& instance=*packet.instance;
        if(instance.revoked.load()||instance.fault.load())++cancelled;
        else{
            if(instance.system.run(instance.state,&packet.batch)==1)++delivered;
            else {instance.fault.store(true);++failed;}
            peakWorkNs=std::max(peakWorkNs,ns(Timer::now()-now));
        }
        ++retired;
        packets.pop();
    }
};
}
struct Runtime::Binding {
    Data* origin;
    entities::Registry* registry;
    uint64_t world,generation;
    std::shared_ptr<const Libraries> libraries;
    std::vector<std::shared_ptr<Instance>> entries;
    std::unique_ptr<Exchange> bus;
    std::vector<resources::RecordView> borrowed;
    // Only new ECS entities belong to the transaction. Reset may rebind
    // existing components. Failure must leave those registrations alone.
    std::vector<entities::Handle> registered,provisional;
    explicit Binding(Data* data,entities::Registry& db,uint64_t epoch):
        origin(data),registry(&db),world(db.world()),generation(epoch){}
    ~Binding(){
        for(auto it=provisional.rbegin();it!=provisional.rend();++it)registry->destroy(*it);
    }
    void retire(bool closing=false)noexcept{
        for(auto& e:entries){
            if(closing)e->closing.store(true,std::memory_order_release);
            else e->revoked.store(true,std::memory_order_release);
        }
    }
};
void Runtime::Dispose::operator()(Binding* binding)const noexcept{delete binding;}

struct Runtime::Data {
    const std::thread::id owner=std::this_thread::get_id();
    std::shared_ptr<const Libraries> libraries;
    const Catalog plan;
    std::vector<resources::RecordSource> outputs;
    std::vector<uint32_t> streams;
    std::vector<std::unique_ptr<Queue>> queues;
    Candidate active;
    Counters stats;
    std::counting_semaphore<> available{0};
    bool done{},invoking{};
    std::jthread worker;

    Data(std::span<const std::filesystem::path> paths,std::span<const Service> services,uint64_t schema)
        :libraries(std::make_shared<Libraries>(paths,schema)),plan(libraries->entries,services),
         queues(plan.systems.size()){
        for(uint32_t i=0;i<plan.systems.size();++i)if(!libraries->schemas[i])
            for(auto& port:plan.systems[i].ports)
                check((!schema||plan.streams[port.channel].service==UINT32_MAX)&&!plan.streams[port.channel].type->device,
                      "Host and shared channels require the host schema id");
        for(uint32_t i=0;i<plan.streams.size();++i){
            const auto& port=plan.streams[i];
            auto& type=*port.type;
            if(type.kind!=STUDIO_RESOURCE||port.service!=UINT32_MAX||!port.writers)continue;
            auto& out=outputs.emplace_back(resources::RecordSource{type.name,type.format,type.stride,type.capacity});
            if(type.device){
                out.device=std::shared_ptr<const StudioSharedSource>(libraries,type.device);
                out.leases=port.leases;
            }
            streams.push_back(i);
        }
        for(auto i:plan.background)queues[i]=std::make_unique<Queue>(plan.systems[i],plan,stats);
        if(!plan.background.empty())worker=std::jthread([this](std::stop_token stop){
            size_t cursor=0;
            for(;;){
                available.acquire();
                bool consumed=false;
                for(size_t n=0;n<plan.background.size();++n){
                    auto& queue=*queues[plan.background[cursor]];
                    cursor=(cursor+1)%plan.background.size();
                    if(auto* packet=queue.packets.front()){
                        queue.consume(*packet);
                        consumed=true;
                        break;
                    }
                }
                if(!consumed&&stop.stop_requested())break;
            }
        });
    }

    void collect()noexcept{
        if(!active||!active->bus)return;
        const auto& current=active->bus->stats();
        auto& total=stats.bus;
        total.dispatches+=current.dispatches;
        total.writes+=current.writes;
        total.events+=current.events;
        total.commands+=current.commands;
        total.mutations+=current.mutations;
        total.resources+=current.resources;
        total.removed+=current.removed;
        total.rejected+=current.rejected;
        total.overflow+=current.overflow;
        total.unobserved+=current.unobserved;
        total.copiedBytes+=current.copiedBytes;
        total.peakRows=std::max(total.peakRows,current.peakRows);
        total.reservedBytes=std::max(total.reservedBytes,current.reservedBytes);
    }
    void close()noexcept{
        if(done)return;
        done=true;
        if(active)active->retire(true);
        if(worker.joinable()){
            worker.request_stop();
            available.release();
            worker.join();
        }
        collect();
        active.reset();
        for(auto i:plan.background){
            const auto& q=*queues[i];
            stats.delivered+=q.delivered;
            stats.retired+=q.retired;
            stats.cancelled+=q.cancelled;
            stats.failed+=q.failed;
            stats.peakQueueNs=std::max(stats.peakQueueNs,q.peakQueueNs);
            stats.peakWorkNs=std::max(stats.peakWorkNs,q.peakWorkNs);
        }
    }
    ~Data(){close();}

    bool availableToOwner()const noexcept{
        return owner==std::this_thread::get_id()&&!done&&!invoking;
    }
    bool current()const noexcept{
        if(!availableToOwner()||!active)return false;
        try{return active->world==active->registry->world();}
        catch(const std::logic_error&){return false;} // registry handed off
    }
    void requireOwner()const{
        if(!availableToOwner())throw std::logic_error("Inactive or non-owner native schedule");
    }
    Admission run(uint32_t id,Sample sample,std::span<StudioPort> ports){
        if(!live(id,sample.version))return Admission::Disabled;
        const auto& system=plan.systems[id];
        const auto& e=active->entries[id];
        const auto& spec=e->system;
        auto& bus=*active->bus;
        if(e->binding.replay&&(spec.flags&STUDIO_LIVE_ONLY))return Admission::Skipped;
        const auto& delivery=sample.delivery;
        PeriodicSample cadence{};
        if(spec.rateHz>0){
            if(!e->clock.rate())e->clock.start(delivery.seconds,spec.rateHz);
            cadence=e->clock.take(delivery.seconds);
        }
        if(!cadence&&(spec.rateHz>0||system.watched)&&
           !(system.watched&&bus.changed(id,ports)))return Admission::Skipped;
        auto* io=bus.prepare(id,ports);
        StudioBatch batch{delivery.frame,sample.tick,cadence.skipped,delivery.seconds,cadence.delay,
                          delivery.presented,delivery.retiring,bool(cadence),spec.count,io,e.get(),Instance::cancelled};
        if(spec.phase==STUDIO_ASYNC){
            ++stats.due;
            stats.skipped+=cadence.skipped;
            stats.maxDelay=std::max(stats.maxDelay,cadence.delay);
            auto& queue=*queues[id];
            const bool sent=queue.send(e,batch,stats);
            bus.cancel(id); // the worker sees a snapshot, never this cell
            if(!sent){
                ++stats.overflow;
                for(size_t i=0;i<spec.count;++i)if(spec.ports[i].channel->kind==STUDIO_EVENT)
                    stats.lostEvents+=io[i].read.count;
                return Admission::Skipped;
            }
            ++stats.queued;
            stats.peakSlots=std::max(stats.peakSlots,uint64_t(queue.packets.size()));
            available.release();
            return Admission::Accepted;
        }
        invoking=true;
        bool result;
        try{result=spec.run(e->state,&batch)==1;}
        catch(...){result=false;}
        invoking=false;
        if(!result)bus.cancel(id);
        else if(bus.commit(id,ports))return Admission::Accepted;
        e->fault.store(true);
        ++stats.failed;
        return Admission::Failed;
    }
    bool live(uint32_t id,resources::Version version){
        auto& e=*active->entries[id];
        if(e.revoked.load(std::memory_order_relaxed)||e.fault.load(std::memory_order_acquire))return false;
        if(!active->registry->alive(e.handle())){
            e.revoked.store(true,std::memory_order_release);
            ++stats.disabled;
            return false;
        }
        if(!version||version.world!=active->world||version.generation!=active->generation){
            ++stats.rejected;
            return false;
        }
        return true;
    }
};

Runtime::Runtime(std::span<const std::filesystem::path> paths,std::span<const Service> services,uint64_t id)
    :data(std::make_unique<Data>(paths,services,id)){}
Runtime::~Runtime()=default;
void Runtime::requireOwner()const{data->requireOwner();}
Counters& Runtime::counters()noexcept{return data->stats;}
Runtime::EventSet Runtime::listen(std::span<const std::string_view> names)const{
    data->requireOwner();
    return Exchange::listen(data->plan,data->libraries,names);
}
bool Runtime::subscribe(EventSet&& events)noexcept{
    if(!data->current())return false;
    auto& bus=*data->active->bus;
    if(!bus.subscribe(std::move(events),data->libraries.get()))return false;
    auto& peak=data->stats.bus.reservedBytes;
    peak=std::max(peak,bus.stats().reservedBytes);
    return true;
}
std::span<const uint32_t> Runtime::pulses(uint64_t frame)const noexcept{
    if(!data->current())return {};
    return data->active->bus->pulses(frame);
}
const Catalog& Runtime::catalog()const noexcept{return data->plan;}
uint64_t Runtime::world()const{
    data->requireOwner();
    return data->active?data->active->world:0;
}
std::span<const resources::RecordSource> Runtime::sources()const noexcept{return data->outputs;}
resources::Records Runtime::capture(std::span<const uint32_t> selection,uint64_t world,uint64_t generation,uint64_t display){
    data->requireOwner();
    auto* a=data->active.get();
    check(a&&a->world==world&&a->generation==generation&&a->registry->world()==world&&display&&
          selection.size()<=a->borrowed.size(),"Stale resource snapshot");
    auto target=std::span(a->borrowed).first(selection.size());
    for(uint32_t i=0;i<target.size();++i){
        auto source=selection[i];
        auto index=data->streams.at(source);
        auto row=a->bus->read(index);
        const auto slice=a->bus->device(index);
        target[i]={source,{world,generation,row.sequence},{slice.firstByte,row.stride,row.count},
                   {static_cast<const std::byte*>(row.data),row.data?size_t(row.stride)*row.count:0},row.timestampNs,slice};
    }
    return {world,generation,display,target};
}
Exchange& Runtime::exchange(){
    data->requireOwner();
    if(!data->active)throw std::logic_error("Inactive native world");
    return *data->active->bus;
}
Runtime::Candidate Runtime::stage(entities::Registry& registry,uint64_t generation,double rate,bool replay){
    data->requireOwner();
    check(generation&&rate>0&&std::isfinite(rate),"Invalid native world clock");
    if(data->active&&data->active->world==registry.world())
        throw std::invalid_argument("Staging over a live native world");
    Candidate next(new Binding(data.get(),registry,generation));
    next->libraries=data->libraries;
    const auto& systems=data->plan.systems;
    next->entries.reserve(systems.size());
    const auto total=systems.size()+next->libraries->objects.size();
    next->registered.reserve(total);
    next->provisional.reserve(total);
    auto bind=[&](const char* scope,const char* name){
        auto id=uint32_t(next->registered.size());
        auto h=registry.find(scope,name);
        if(!h){
            h=registry.create(scope,name);
            next->provisional.push_back(h);
            registry.emplace<Registration>(h,id);
        }
        auto* reg=registry.get<Registration>(h);
        check(reg&&reg->index==id,"Native registration collision");
        next->registered.push_back(h);
    };
    for(auto& spec:systems)bind("native",spec.entry->name);
    for(auto& object:next->libraries->objects)bind(object.scope,object.name);
    // Resolve entity names only after all systems have registered.
    for(auto& spec:systems){
        auto h=registry.find("native",spec.entry->name);
        StudioStart start{{h.world,h.key,generation,rate,replay},&registry,resolve};
        next->entries.push_back(std::make_shared<Instance>(*spec.entry,start));
    }
    next->bus=std::make_unique<Exchange>(data->plan,registry);
    next->borrowed.resize(data->outputs.size());
    return next;
}
void Runtime::activate(Candidate&& next){
    data->requireOwner();
    check(next&&next->origin==data.get()&&next->world==next->registry->world()&&
          (!data->active||next->generation>data->active->generation),"Invalid native activation");
    for(auto h:next->registered)
        check(next->registry->alive(h),"Native binding was revoked before activation");
    decltype(next->provisional){}.swap(next->provisional);
    decltype(next->registered){}.swap(next->registered);
    data->collect();
    if(data->active){
        data->active->retire();
        next->bus->inherit(*data->active->bus);
    }
    data->active=std::move(next);
}
std::span<const uint32_t> Runtime::before()const noexcept{return data->plan.before;}
std::string_view Runtime::name(uint32_t id)const{return data->plan.systems.at(id).entry->name;}
entities::Handle Runtime::handle(uint32_t id)const{
    data->requireOwner();
    return data->active?data->active->entries.at(id)->handle():entities::Handle{};
}
Admission Runtime::invoke(uint32_t id,Sample sample,std::span<StudioPort> services){
    data->requireOwner();
    if(!data->active||id>=data->plan.systems.size()||data->plan.systems[id].entry->phase!=STUDIO_BEFORE)
        throw std::logic_error("Missing native task");
    return data->run(id,sample,services);
}
void Runtime::dispatch(Sample sample,std::span<StudioPort> services){
    data->requireOwner();
    if(!data->active)throw std::logic_error("Inactive native publication");
    for(auto id:data->plan.after)data->run(id,sample,services);
    for(auto id:data->plan.background)data->run(id,sample,services);
    auto& world=*data->active;
    const auto v=sample.version;
    if(v&&v.world==world.world&&v.generation==world.generation)
        world.bus->end(sample.delivery.frame);
    else world.bus->end();
}

Counters Runtime::finish(std::ostream* out){
    if(!data->done)data->requireOwner();
    data->close();
    const auto& c=data->stats;
    if(out)*out<<"native systems="<<data->plan.systems.size()<<" input="<<c.received<<" changed="<<c.changed
               <<" rejected="<<c.rejected<<" disabled="<<c.disabled<<" failed="<<c.failed
               <<" due="<<c.due<<" skipped="<<c.skipped<<" queued="<<c.queued
               <<" overflow="<<c.overflow<<" lost_events="<<c.lostEvents<<" delivered="<<c.delivered
               <<" retired="<<c.retired<<" cancelled="<<c.cancelled<<" peak_slots="<<c.peakSlots
               <<" reserved_bytes="<<c.reservedBytes<<" copied_bytes="<<c.copiedBytes
               <<" peak_queue_ns="<<c.peakQueueNs<<" peak_work_ns="<<c.peakWorkNs<<" max_delay_s="<<c.maxDelay<<'\n';
    if(out&&c.bus.writes)*out<<"native_bus batches="<<c.bus.dispatches<<" writes="<<c.bus.writes
       <<" events="<<c.bus.events<<" commands="<<c.bus.commands<<" changes="<<c.bus.mutations
       <<" removed="<<c.bus.removed<<" publications="<<c.bus.resources<<" rejected="<<c.bus.rejected
       <<" overflow="<<c.bus.overflow<<" unobserved="<<c.bus.unobserved<<" copied_bytes="<<c.bus.copiedBytes
       <<" peak_rows="<<c.bus.peakRows<<" reserved_bytes="<<c.bus.reservedBytes<<'\n';
    return c;
}
} // namespace studio::native
