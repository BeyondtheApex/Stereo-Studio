// Host-side admission and retirement. No SDK headers, static foundation,
// solver worker, pool or DLL lookup until an actual provider is requested.
#include "Physics.hpp"
#include "SolverLayout.hpp"
#include "core/Path.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <map>
#if defined(_WIN32)
#include <windows.h>
#endif

#if defined(STUDIO_SOLVER_BUILTIN)
extern "C" const StudioSolver* studio_solver_v1(uint32_t,uint32_t)noexcept;
#endif

namespace studio {
namespace {
using solver_detail::record;
[[noreturn]] void failed(const StudioSolverFailure& reason){
    auto text=std::string(reason.text,std::find(reason.text,std::end(reason.text),'\0'));
    if(text.empty())text="Solver provider rejected a request without a diagnostic";
    switch(reason.code){
    case STUDIO_SOLVER_ARGUMENT:throw std::invalid_argument(text);
    case STUDIO_SOLVER_RANGE:throw std::out_of_range(text);
    case STUDIO_SOLVER_LOGIC:throw std::logic_error(text);
    case STUDIO_SOLVER_MEMORY:throw std::bad_alloc();
    default:throw std::runtime_error(text);
    }
}

const StudioSolver* resolve(StudioSolverQuery query){
    const auto* api=query?query(STUDIO_SOLVER_ABI,STUDIO_SOLVER_LAYOUT):nullptr;
    if(!api||api->abi!=STUDIO_SOLVER_ABI||api->size!=sizeof(StudioSolver)||
       api->layout!=STUDIO_SOLVER_LAYOUT||api->deviceSize!=sizeof(StudioSolverDevice)||
       api->configSize!=sizeof(StudioSolverConfig)||api->inputSize!=sizeof(StudioSolverInput)||
       api->stateSize!=sizeof(StudioSolverState)||api->metricsSize!=sizeof(StudioSolverMetrics))
        throw std::invalid_argument("Incompatible solver provider ABI or layout");
    if(!api->open||!api->close||!api->create||!api->destroy||!api->reset||!api->loop||
       !api->step||!api->publish||!api->state||!api->body||!api->reactions||!api->lane||
       !api->view||!api->metrics||!api->queueCalls||!api->storage||!api->profile||!api->intervals)
        throw std::invalid_argument("Incomplete solver provider function table");
    if(api->processLibraryCount>32||(api->processLibraryCount&&!api->processLibraries))
        throw std::invalid_argument("Invalid solver dependency declaration");
    return api;
}

#if defined(_WIN32)
struct Release {void operator()(HMODULE library)const noexcept{FreeLibrary(library);}};
using Library=std::unique_ptr<std::remove_pointer_t<HMODULE>,Release>;
std::filesystem::path executable(){
    std::wstring text(32768,L'\0');
    const auto length=GetModuleFileNameW(nullptr,text.data(),DWORD(text.size()));
    if(!length||length>=text.size())throw std::runtime_error("Cannot locate executable for solver provider");
    text.resize(length);
    return std::filesystem::path(text).parent_path();
}
Library load(const std::filesystem::path& file){
    Library library(LoadLibraryExW(file.c_str(),nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS));
    if(!library){
        const auto code=GetLastError();
        throw std::system_error(int(code),std::system_category(),"Cannot load solver provider or dependency "+pathText(file));
    }
    return library;
}

void retainCode(const StudioSolver& api){
    if(!api.processLibraryCount)return;
    // Delay imports with no matching unload protocol must be owned once.
    // Only auxiliary binaries installed by the application may be pinned.
    static std::mutex guard;
    static std::map<std::filesystem::path,Library> active;
    std::lock_guard lock(guard);
    const auto folder=executable();
    std::map<std::filesystem::path,Library> next;
    for(uint32_t i=0;i<api.processLibraryCount;++i){
        const auto* value=api.processLibraries[i];
        if(!value||!*value)throw std::invalid_argument("Missing solver dependency name");
        const auto name=utf8Path(value);
        if(name.has_parent_path()||name.has_root_path()||name.extension()!=".dll")
            throw std::invalid_argument("Expected an application-local solver DLL basename");
        const auto path=folder/name;
        if(!active.contains(path)&&!next.contains(path))next.emplace(path,load(path));
    }
    // Commit only a complete set. A failure unwinds all new references.
    active.merge(next);
}
#endif
struct Registration {
#if defined(_WIN32)
    Library library;
#endif
    const StudioSolver* api{};
    explicit Registration(StudioSolverQuery query):api(resolve(query)){}
    explicit Registration(const std::filesystem::path& path){
#if defined(_WIN32)
        if(!path.is_absolute()||_wcsicmp(path.extension().c_str(),L".dll")!=0)
            throw std::invalid_argument("Expected absolute solver DLL path");
        library=load(path);
        const auto address=GetProcAddress(library.get(),"studio_solver_v1");
        if(!address)throw std::runtime_error("Missing studio_solver_v1 in "+pathText(path));
        api=resolve(std::bit_cast<StudioSolverQuery>(address));
#else
        throw std::runtime_error("Solver DLLs require Windows");
#endif
    }
#if defined(STUDIO_SOLVER_MODULE)
    Registration():Registration(executable()/"studio_physx.dll"){}
#elif defined(STUDIO_SOLVER_BUILTIN)
    Registration():Registration(studio_solver_v1){}
#else
    Registration(){
        throw std::runtime_error("Physics requested but this build excludes the solver provider (STUDIO_PHYSICS_PROVIDER=NONE)");
    }
#endif
};

uint32_t count(size_t n){
    if(n>UINT32_MAX)throw std::length_error("Solver batch exceeds the ABI record count");
    return uint32_t(n);
}
template<size_t N,class T> void copy(float (&to)[N],const T& from){
    static_assert(sizeof(to)==sizeof(T));
    std::memcpy(to,&from,sizeof(to));
}
StudioSolverConfig settings(const PhysicsConfig& v){
    StudioSolverConfig out{};
    out.tableTop=v.tableTop;
    copy(out.tableCenter,v.tableCenter);
    copy(out.tableHalfExtent,v.tableHalfExtent);
    copy(out.propStart,v.propStart);
    out.propRadius=v.propRadius;
    copy(out.handStart,v.handStart);
    out.handRadius=v.handRadius;
    out.fixedDt=v.fixedDt;
    out.backend=uint32_t(v.backend);
    out.frameSlots=v.frameSlots;
    out.enableProfiling=v.enableProfiling;
    out.enablePad=v.enablePad;
    out.enableFluid=v.enableFluid;
    out.bodies=v.bodies.data();
    out.bodyCount=count(v.bodies.size());
    out.bodyStride=sizeof(SceneBody);
    out.enableTable=v.enableTable;
    out.enableProp=v.enableProp;
    out.enableHand=v.enableHand;
    copy(out.padCenter,v.padCenter);
    copy(out.fluidCenter,v.fluidCenter);
    out.prewarm=v.prewarm;
    out.enableJointReports=v.enableJointReports;
    out.warmLoads=v.warmLoads;
    out.warmDrives=v.warmDrives;
    return out;
}

// The callback table and its lifetime never contain a C++ SDK object. Each
// live or prepared world owns one host-side ticket, allocated before setup.
// On a failed submission that ticket becomes the final owner of both the
// provider and DLL until the device owner proves terminal completion.
struct Services:std::enable_shared_from_this<Services> {
    std::shared_ptr<void> provider;
    PhysicsDevice device;
    Services(std::shared_ptr<void> pin,const PhysicsDevice& source):provider(std::move(pin)),device(source){}
    struct Ticket:gpu::FailedSubmissions::Entry {
        std::shared_ptr<Services> services;
        void* world{};
        StudioSolverRelease release{};
        explicit Ticket(std::shared_ptr<Services> owner)
            :Entry(owner->device.device,retire),services(std::move(owner)){}
        static void retire(Entry* ptr,VkResult completion)noexcept{
            std::unique_ptr<Ticket> ticket(static_cast<Ticket*>(ptr));
            ticket->release(ticket->world,completion);
        }
    };
    static Services& get(void* token)noexcept{return *static_cast<Services*>(token);}
    StudioSolverDevice bindings()noexcept{
        StudioSolverDevice out{};
        out.instance=device.instance;
        out.physicalDevice=device.physicalDevice;
        out.device=device.device;
        out.queue=device.queue;
        out.consumer=device.consumer;
        out.family=device.family;
        out.apiVersion=device.apiVersion;
        out.timelineSemaphore=device.timelineSemaphore;
        out.synchronization2=device.synchronization2;
        out.calibratedTimestamps=device.calibratedTimestamps;
        out.traceSubmissions=device.traceSubmissions;
        out.token=this;
        if(device.queueMutex){
            out.lock=[](void* ptr)noexcept{get(ptr).device.queueMutex->lock();};
            out.unlock=[](void* ptr)noexcept{get(ptr).device.queueMutex->unlock();};
        }
        if(device.storage.bind)out.bind=[](void* ptr,VkBuffer buffer,const VkMemoryRequirements* req,
                                            uint32_t host,void** allocation,void** mapping)noexcept{
            auto& storage=get(ptr).device.storage;
            return storage.bind(storage.user,buffer,*req,host!=0,*allocation,*mapping);
        };
        if(device.storage.release)out.release=[](void* ptr,void* allocation)noexcept{
            auto& storage=get(ptr).device.storage;
            storage.release(storage.user,allocation);
        };
        if(device.failedSubmissions){
            out.status=[](void* ptr)noexcept{return get(ptr).device.failedSubmissions->status();};
            out.retiring=[](void* ptr,VkDevice dev)noexcept{return get(ptr).device.failedSubmissions->retiring(dev);};
            out.reserve=[](void* ptr)noexcept->void*{
                return new(std::nothrow) Ticket(get(ptr).shared_from_this());
            };
            out.discard=[](void* ptr)noexcept{delete static_cast<Ticket*>(ptr);};
            out.retain=[](void* ptr,void* world,StudioSolverRelease release,VkResult error)noexcept{
                auto& ticket=*static_cast<Ticket*>(ptr);
                ticket.world=world;
                ticket.release=release;
                return uint32_t(ticket.services->device.failedSubmissions->hold(ticket,error));
            };
        }
        return out;
    }
};
} // namespace

struct PhysicsSdk::Runtime {
    Registration registration;
    void* context{};
    explicit Runtime(Registration source):registration(std::move(source)){
#if defined(_WIN32)
        retainCode(*registration.api);
#endif
        StudioSolverFailure error{};
        context=registration.api->open(&error);
        if(!context)failed(error);
    }
    ~Runtime(){registration.api->close(context);}
};
PhysicsSdk::PhysicsSdk():runtime_(std::make_shared<Runtime>(Registration{})){}
PhysicsSdk::PhysicsSdk(StudioSolverQuery query,const std::function<void(void*)>& configure)
    :runtime_(std::make_shared<Runtime>(Registration{query})){
    if(configure)configure(runtime_->context);
}

void PhysicsProvider::check()const{
    if(!enabled)throw std::invalid_argument("Required solver port studio_solver_v1 is disabled");
    if(supplied||!installed.expired())return;
    if(module)(void)Registration{module()};
    else (void)Registration{};
}

PhysicsSdk PhysicsProvider::acquire(const PhysicsDevice& device){
    if(!enabled)throw std::invalid_argument("Required solver port studio_solver_v1 is disabled");
    if(device.failedSubmissions&&device.failedSubmissions->status()!=VK_SUCCESS)
        throw std::runtime_error("Physics device stopped after failed Vulkan retirement");
    if(supplied)return *supplied;
    if(auto retained=installed.lock())return PhysicsSdk(retained);
    PhysicsSdk fresh=module?PhysicsSdk(std::make_shared<PhysicsSdk::Runtime>(Registration(module()))):PhysicsSdk{};
    installed=fresh.runtime_;
    return fresh;
}

struct Physics::Impl {
    std::shared_ptr<PhysicsSdk::Runtime> runtime;
    std::shared_ptr<Services> services;
    const StudioSolver& api;
    void* world{};
    PhysicsState latest{};
    PhysicsPublishMetrics profile{};
    Impl(std::shared_ptr<PhysicsSdk::Runtime> sdk,const PhysicsDevice& device,const PhysicsConfig& cfg)
        :runtime(std::move(sdk)),services(std::make_shared<Services>(runtime,device)),api(*runtime->registration.api){
        const auto host=services->bindings();
        const auto next=settings(cfg);
        StudioSolverFailure error{};
        world=api.create(runtime->context,&host,&next,&error);
        if(!world)failed(error);
        refresh();
    }
    ~Impl(){api.destroy(world);}
    void refresh()noexcept{
        StudioSolverState held;
        api.state(world,&held);
        latest=record<PhysicsState>(held);
    }
    void loop(uint32_t operation){
        StudioSolverFailure error{};
        if(!api.loop(world,operation,&error))failed(error);
        if(operation==STUDIO_SOLVER_REWIND)refresh();
    }
};

Physics::Physics(const PhysicsDevice& device,const PhysicsConfig& cfg)
    :Physics(PhysicsProvider{}.acquire(device),device,cfg){}
Physics::Physics(const PhysicsSdk& sdk,const PhysicsDevice& device,const PhysicsConfig& cfg){
    if(!sdk.runtime_)throw std::invalid_argument("Missing solver provider");
    impl_=std::make_unique<Impl>(sdk.runtime_,device,cfg);
}
Physics::Physics(const Physics& domain,const PhysicsConfig& cfg)
    :impl_(std::make_unique<Impl>(domain.impl_->runtime,domain.impl_->services->device,cfg)){}
Physics::~Physics()=default;

void Physics::reset(const PhysicsConfig& cfg){
    const auto next=settings(cfg);
    StudioSolverFailure error{};
    if(!impl_->api.reset(impl_->world,&next,&error))failed(error);
    impl_->refresh();
}
void Physics::prepareLoop(){impl_->loop(STUDIO_SOLVER_PREPARE);}
void Physics::rewindLoop(){impl_->loop(STUDIO_SOLVER_REWIND);}
void Physics::finishLoop(){impl_->loop(STUDIO_SOLVER_FINISH);}
PhysicsState Physics::step(const PhysicsInput& input){
    StudioSolverInput request{};
    request.generation=input.generation?input.generation:impl_->latest.generation;
    request.effectiveTick=input.effectiveTick?input.effectiveTick:impl_->latest.tick+1;
    copy(request.target,input.target);
    request.grip=input.grip;
    request.slot=input.frameSlot;
    request.maxContactPairs=input.maxContactPairs;
    request.output=uint32_t(input.output);
    request.posesOnly=input.posesOnly;
    request.loads=input.loads.data();
    request.loadCount=count(input.loads.size());
    request.loadStride=sizeof(BodyLoad);
    request.drives=input.drives.data();
    request.driveCount=count(input.drives.size());
    request.driveStride=sizeof(BodyDrive);
    request.reactions=input.reactions.data();
    request.reactionCount=count(input.reactions.size());
    request.reactionStride=sizeof(JointReaction);
    request.topology=input.topology?input.topology:impl_->latest.topology;
    request.colliders=input.colliders.data();
    request.colliderCount=count(input.colliders.size());
    request.colliderStride=sizeof(ColliderSize);
    request.receipt=input.receipt;
    if(input.receipt)*input.receipt={};
    StudioSolverState result;
    StudioSolverFailure error{};
    if(!impl_->api.step(impl_->world,&request,&result,&error))failed(error);
    if(result.tick==impl_->latest.tick){
        // Rejected input returns a republished copy without changing the
        // authoritative sample's one-shot contact flags.
        impl_->refresh();
        return record<PhysicsState>(result);
    }
    impl_->latest=record<PhysicsState>(result);
    return impl_->latest;
}
PhysicsState Physics::publish(uint32_t slot){
    StudioSolverState result;
    StudioSolverFailure error{};
    if(!impl_->api.publish(impl_->world,slot,&result,&error))failed(error);
    // A repeated publication clears one-shot edges only in the returned copy.
    impl_->refresh();
    return record<PhysicsState>(result);
}
const PhysicsState& Physics::state()const{return impl_->latest;}
std::optional<RigidState> Physics::bodyState(uint32_t id)const{
    StudioSolverRigid result;
    StudioSolverFailure error{};
    if(!impl_->api.body(impl_->world,id,&result,&error)){
        if(error.code)failed(error);
        return {};
    }
    return record<RigidState>(result);
}
bool Physics::readReactions(std::span<JointReaction> output,uint64_t generation)const{
    StudioSolverFailure error{};
    if(impl_->api.reactions(impl_->world,output.data(),count(output.size()),sizeof(JointReaction),generation,&error))
        return true;
    if(error.code)failed(error);
    return false;
}
PhysicsMetrics Physics::metrics()const{
    StudioSolverMetrics result;
    impl_->api.metrics(impl_->world,&result);
    return record<PhysicsMetrics>(result);
}
uint64_t Physics::profiledQueueCalls()const noexcept{return impl_->api.queueCalls(impl_->world);}
std::optional<PhysicsStorage> Physics::storage(bool standby)const{
    StudioSolverStorage result;
    if(impl_->api.storage(impl_->world,standby,&result))return record<PhysicsStorage>(result);
    return {};
}
const PhysicsPublishMetrics& Physics::lastPublish()const noexcept{
    StudioSolverProfile result;
    impl_->api.profile(impl_->world,&result);
    impl_->profile=record<PhysicsPublishMetrics>(result);
    return impl_->profile;
}
bool Physics::lastComputeIntervals(std::span<PhysicsInterval> output)const noexcept{
    std::array<StudioSolverInterval,128> values;
    if(output.size()>values.size()||!impl_->api.intervals(impl_->world,values.data(),uint32_t(output.size())))
        return false;
    if(!output.empty())std::memcpy(output.data(),values.data(),output.size_bytes());
    return true;
}
std::span<const std::byte> Physics::mappedTransforms()const{
    StudioSolverView view;
    impl_->api.view(impl_->world,&view);
    return {static_cast<const std::byte*>(view.mapped),view.mappedBytes};
}
gpu::TimelinePoint Physics::publicationReady()const noexcept{
    StudioSolverView view;
    impl_->api.view(impl_->world,&view);
    return {view.timeline,view.value};
}
std::optional<uint32_t> Physics::packedIndex(uint32_t id)const{
    uint32_t index{};
    if(impl_->api.lane(impl_->world,id,&index))return index;
    return {};
}
} // namespace studio
