#include "PhysxSolver.hpp"
#include "SolverLayout.hpp"
#include "SolverTime.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <cstdio>
#include <stdexcept>

namespace studio::solver_detail {
namespace {
template<class Work> auto guarded(StudioSolverFailure* error,Work&& work)noexcept -> decltype(work()){
    if(!error)return {};
    error->code=0;
    error->text[0]='\0';
    auto fail=[&](uint32_t code,const char* text){
        error->code=code;
        std::snprintf(error->text,sizeof(error->text),"%s",text);
    };
    try{return work();}
    catch(const std::bad_alloc& ex){fail(STUDIO_SOLVER_MEMORY,ex.what());}
    catch(const std::out_of_range& ex){fail(STUDIO_SOLVER_RANGE,ex.what());}
    catch(const std::invalid_argument& ex){fail(STUDIO_SOLVER_ARGUMENT,ex.what());}
    catch(const std::logic_error& ex){fail(STUDIO_SOLVER_LOGIC,ex.what());}
    catch(const std::exception& ex){fail(STUDIO_SOLVER_ERROR,ex.what());}
    catch(...){fail(STUDIO_SOLVER_ERROR,"Unknown solver failure");}
    return {};
}
void require(bool ok,const char* why){
    if(!ok)throw std::invalid_argument(why);
}

// Materialize incoming, possibly unaligned byte rows as provider-owned
// objects. Reuse storage. This never copies solved vertex or pose buffers.
template<class T> std::span<T> rows(std::vector<T>& store,const void* src,uint32_t count,uint32_t stride){
    require(stride==sizeof(T)&&(!count||src),"Invalid solver batch length or stride");
    if(count>store.size())store.resize(count);
    if(count)std::memcpy(store.data(),src,size_t(count)*stride);
    return {store.data(),count};
}

PhysicsConfig config(const StudioSolverConfig& in){
    require(in.backend<=STUDIO_SOLVER_CPU,"Invalid solver backend");
    PhysicsConfig result;
    result.tableTop=in.tableTop;
    result.tableCenter=record<glm::vec2>(in.tableCenter);
    result.tableHalfExtent=record<glm::vec2>(in.tableHalfExtent);
    result.propStart=record<glm::vec3>(in.propStart);
    result.propRadius=in.propRadius;
    result.handStart=record<glm::vec3>(in.handStart);
    result.handRadius=in.handRadius;
    result.fixedDt=in.fixedDt;
    result.backend=PhysicsBackend(in.backend);
    result.frameSlots=in.frameSlots;
    result.enableProfiling=in.enableProfiling!=0;
    result.enablePad=in.enablePad!=0;
    result.enableFluid=in.enableFluid!=0;
    rows(result.bodies,in.bodies,in.bodyCount,in.bodyStride);
    result.enableTable=in.enableTable!=0;
    result.enableProp=in.enableProp!=0;
    result.enableHand=in.enableHand!=0;
    result.padCenter=record<glm::vec2>(in.padCenter);
    result.fluidCenter=record<glm::vec2>(in.fluidCenter);
    result.prewarm=in.prewarm!=0;
    result.enableJointReports=in.enableJointReports!=0;
    result.warmLoads=in.warmLoads!=0;
    result.warmDrives=in.warmDrives!=0;
    return result;
}

struct Scene {
    PhysxSolver solver;
    std::vector<BodyLoad> loads;
    std::vector<BodyDrive> drives;
    std::vector<JointReaction> reactions;
    std::vector<ColliderSize> colliders;
    uint64_t batches{},rowCount{},bytes{};
    Scene(const PhysxContext& context,const StudioSolverDevice& device,const PhysicsConfig& settings)
        :solver(context,device,settings){reserve(settings);}
    void reserve(const PhysicsConfig& settings){
        if(settings.warmLoads)loads.reserve(settings.bodies.size()+1);
        if(settings.warmDrives)drives.reserve(settings.bodies.size()+1);
        if(settings.enableJointReports)reactions.reserve(settings.bodies.size()+3);
    }
    void feedback(void* dest,std::span<JointReaction> values){
        if(!values.empty())std::memcpy(dest,values.data(),values.size_bytes());
    }
    PhysicsState step(const StudioSolverInput& in){
        require(in.output<=STUDIO_SOLVER_ADVANCE_ONLY&&in.grip<=1&&in.posesOnly<=1,"Invalid solver request");
        PhysicsInput input;
        if(in.receipt){
            *in.receipt={};
            in.receipt->generation=in.generation;
            in.receipt->requestedTick=in.effectiveTick;
            in.receipt->receivedNs=solverTimeNs();
            input.receipt=in.receipt;
        }
        input.target=record<glm::vec3>(in.target);
        input.grip=in.grip!=0;
        input.frameSlot=in.slot;
        input.maxContactPairs=in.maxContactPairs;
        input.generation=in.generation;
        input.effectiveTick=in.effectiveTick;
        input.output=PhysicsOutput(in.output);
        input.posesOnly=in.posesOnly!=0;
        input.loads=rows(loads,in.loads,in.loadCount,in.loadStride);
        input.drives=rows(drives,in.drives,in.driveCount,in.driveStride);
        input.reactions=rows(reactions,in.reactions,in.reactionCount,in.reactionStride);
        input.topology=in.topology;
        input.colliders=rows(colliders,in.colliders,in.colliderCount,in.colliderStride);
        ++batches;
        rowCount+=input.loads.size()+input.drives.size()+input.reactions.size()+input.colliders.size();
        bytes+=input.loads.size_bytes()+input.drives.size_bytes()+2*input.reactions.size_bytes()+input.colliders.size_bytes();
        const auto result=solver.step(input);
        feedback(in.reactions,input.reactions);
        if(in.receipt){
            in.receipt->topology=result.topology;
            in.receipt->feedbackTick=result.tick;
            in.receipt->feedbackNs=solverTimeNs();
        }
        return result;
    }
};
Scene& scene(void* ptr)noexcept{return *static_cast<Scene*>(ptr);}

void* open(StudioSolverFailure* error)noexcept{
    return guarded(error,[]{return new PhysxContext;});
}
void close(void* context)noexcept{delete static_cast<PhysxContext*>(context);}
void* create(void* context,const StudioSolverDevice* device,const StudioSolverConfig* settings,
             StudioSolverFailure* error)noexcept{
    return guarded(error,[&]{
        require(context&&device&&settings,"Missing solver setup");
        require(bool(device->lock)==bool(device->unlock)&&bool(device->bind)==bool(device->release),
                "Missing paired solver service callback");
        const bool lifetime=device->status||device->retiring||device->reserve||device->discard||device->retain;
        require(!lifetime||(device->status&&device->retiring&&device->reserve&&device->discard&&device->retain),
                "Incomplete solver retirement service");
        return new Scene(*static_cast<PhysxContext*>(context),*device,config(*settings));
    });
}
void destroy(void* world)noexcept{delete static_cast<Scene*>(world);}
uint32_t reset(void* world,const StudioSolverConfig* settings,StudioSolverFailure* error)noexcept{
    return guarded(error,[&]{
        require(world&&settings,"Missing solver reset data");
        const auto next=config(*settings);
        auto& current=scene(world);
        // Complete all fallible host-side staging before committing the reset.
        current.reserve(next);
        current.solver.reset(next);
        current.batches=current.rowCount=current.bytes=0;
        return 1u;
    });
}
uint32_t loop(void* world,uint32_t operation,StudioSolverFailure* error)noexcept{
    return guarded(error,[&]{
        require(world!=nullptr,"Missing solver");
        auto& current=scene(world);
        switch(operation){
        case STUDIO_SOLVER_PREPARE:current.solver.prepareLoop();break;
        case STUDIO_SOLVER_REWIND:
            current.solver.rewindLoop();
            current.batches=current.rowCount=current.bytes=0;
            break;
        case STUDIO_SOLVER_FINISH:current.solver.finishLoop();break;
        default:throw std::invalid_argument("Unknown solver loop operation");
        }
        return 1u;
    });
}
uint32_t step(void* world,const StudioSolverInput* input,StudioSolverState* result,StudioSolverFailure* error)noexcept{
    return guarded(error,[&]{
        require(world&&input&&result,"Missing solver step data");
        *result=record<StudioSolverState>(scene(world).step(*input));
        return 1u;
    });
}
uint32_t publish(void* world,uint32_t slot,StudioSolverState* result,StudioSolverFailure* error)noexcept{
    return guarded(error,[&]{
        require(world&&result,"Missing solver publication");
        *result=record<StudioSolverState>(scene(world).solver.publish(slot));
        return 1u;
    });
}
void state(void* world,StudioSolverState* result)noexcept{
    *result=record<StudioSolverState>(scene(world).solver.state());
}
uint32_t body(void* world,uint32_t id,StudioSolverRigid* result,StudioSolverFailure* error)noexcept{
    return guarded(error,[&]{
        require(world&&result,"Missing solver body destination");
        const auto value=scene(world).solver.bodyState(id);
        if(!value)return 0u;
        *result=record<StudioSolverRigid>(*value);
        return 1u;
    });
}
uint32_t reactions(void* world,void* output,uint32_t count,uint32_t stride,uint64_t generation,
                   StudioSolverFailure* error)noexcept{
    return guarded(error,[&]{
        require(world!=nullptr,"Missing solver");
        auto& current=scene(world);
        auto values=rows(current.reactions,output,count,stride);
        const auto ok=current.solver.readReactions(values,generation);
        current.feedback(output,values);
        return uint32_t(ok);
    });
}
uint32_t lane(void* world,uint32_t id,uint32_t* result)noexcept{
    const auto index=scene(world).solver.packedIndex(id);
    if(index)*result=*index;
    return uint32_t(index.has_value());
}
void view(void* world,StudioSolverView* result)noexcept{
    const auto& solver=scene(world).solver;
    const auto ready=solver.publicationReady();
    const auto mapped=solver.mappedTransforms();
    *result={ready.timeline,ready.value,mapped.data(),mapped.size()};
}
void metrics(void* world,StudioSolverMetrics* result)noexcept{
    const auto& current=scene(world);
    *result=record<StudioSolverMetrics>(current.solver.metrics());
    result->inputBatches=current.batches;
    result->inputRows=current.rowCount;
    result->inputBytes=current.bytes;
}
uint64_t queueCalls(void* world)noexcept{return scene(world).solver.profiledQueueCalls();}
uint32_t storage(void* world,uint32_t standby,StudioSolverStorage* result)noexcept{
    const auto value=scene(world).solver.storage(standby!=0);
    if(value)*result=record<StudioSolverStorage>(*value);
    return uint32_t(value.has_value());
}
void profile(void* world,StudioSolverProfile* result)noexcept{
    *result=record<StudioSolverProfile>(scene(world).solver.lastPublish());
}
uint32_t intervals(void* world,StudioSolverInterval* result,uint32_t count)noexcept{
    std::array<PhysicsInterval,128> values;
    if(count>values.size()||(count&&!result))return 0;
    if(!scene(world).solver.lastComputeIntervals({values.data(),count}))return 0;
    if(count)std::memcpy(result,values.data(),sizeof(PhysicsInterval)*count);
    return 1;
}
// The locked SDK uses unpaired delay-load requests on Windows. Keep one
// process-owned set of libraries after first use. No solver object is pinned.
constexpr const char* processLibraries[]={
    "PhysXFoundation_64.dll","PhysXCommon_64.dll","PhysX_64.dll","PhysXCooking_64.dll"
};
const StudioSolver api{
    STUDIO_SOLVER_ABI,sizeof(StudioSolver),STUDIO_SOLVER_LAYOUT,sizeof(StudioSolverDevice),
    sizeof(StudioSolverConfig),sizeof(StudioSolverInput),sizeof(StudioSolverState),sizeof(StudioSolverMetrics),
    open,close,create,destroy,reset,loop,step,publish,state,body,reactions,lane,view,metrics,queueCalls,storage,
    profile,intervals,processLibraries,uint32_t(std::size(processLibraries))
};
}
} // namespace studio::solver_detail

extern "C"
#if defined(STUDIO_SOLVER_EXPORT)
__declspec(dllexport)
#endif
const StudioSolver* studio_solver_v1(uint32_t abi,uint32_t layout)noexcept{
    return abi==STUDIO_SOLVER_ABI&&layout==STUDIO_SOLVER_LAYOUT?&studio::solver_detail::api:nullptr;
}
