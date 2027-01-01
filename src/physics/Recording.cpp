#include "Recording.hpp"
#include "SolverLayout.hpp"
#include "SolverTime.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <stdexcept>

namespace studio {
namespace {
using solver_detail::record;
void check(bool ok,const char* reason){
    if(!ok)throw std::invalid_argument(reason);
}
uint32_t fail(StudioSolverFailure* error,const char* message)noexcept{
    if(error){
        error->code=STUDIO_SOLVER_ARGUMENT;
        std::snprintf(error->text,sizeof(error->text),"%s",message);
    }
    return 0;
}
bool finite(glm::vec3 v)noexcept{
    return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z);
}
bool valid(const RigidState& s)noexcept{
    const auto& q=s.rotation;
    const float norm=q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w;
    return finite(s.position)&&finite(s.linearVelocity)&&finite(s.angularVelocity)&&std::abs(norm-1.f)<.001f;
}
template<class T> bool same(const std::vector<T>& expected,const void* data,uint32_t count,uint32_t stride){
    return expected.size()==count&&stride==sizeof(T)&&
        (!count||(data&&std::memcmp(expected.data(),data,size_t(count)*stride)==0));
}
static_assert(sizeof(BodyLoad)==7*sizeof(uint32_t)&&sizeof(BodyDrive)==18*sizeof(uint32_t));

struct Row {
    glm::vec3 target;
    bool grip;
    uint32_t maxContactPairs;
    std::vector<BodyLoad> loads;
    std::vector<BodyDrive> drives;
    StudioSolverState output;
    bool matches(const StudioSolverInput& in)const noexcept{
        return in.output==STUDIO_SOLVER_INTERACTIVE&&!in.posesOnly&&!in.colliderCount&&!in.reactionCount&&
               in.grip==uint32_t(grip)&&in.maxContactPairs==maxContactPairs&&!std::memcmp(&target,in.target,sizeof(target))&&
               same(loads,in.loads,in.loadCount,in.loadStride)&&same(drives,in.drives,in.driveCount,in.driveStride);
    }
};

struct Clip {
    PhysicsConfig config;
    StudioSolverState initial;
    std::vector<Row> rows;
    bool matches(const StudioSolverConfig& in)const noexcept{
        const auto& c=config;
        return in.backend==STUDIO_SOLVER_CPU&&in.fixedDt==c.fixedDt&&in.frameSlots&&
               !in.bodyCount&&!in.enablePad&&!in.enableFluid&&!in.enableJointReports&&
               !in.prewarm&&!in.warmLoads&&!in.warmDrives&&in.enableProp==uint32_t(c.enableProp)&&
               in.enableHand==uint32_t(c.enableHand)&&in.enableTable==uint32_t(c.enableTable)&&in.tableTop==c.tableTop&&
               in.propRadius==c.propRadius&&in.handRadius==c.handRadius&&
               !std::memcmp(&c.tableCenter,in.tableCenter,sizeof(in.tableCenter))&&
               !std::memcmp(&c.tableHalfExtent,in.tableHalfExtent,sizeof(in.tableHalfExtent))&&
               !std::memcmp(&c.handStart,in.handStart,sizeof(in.handStart))&&
               !std::memcmp(&c.propStart,in.propStart,sizeof(in.propStart));
    }
};
using Context=std::shared_ptr<const Clip>;
struct Cursor {
    const Clip& clip;
    uint64_t generation;
    uint32_t slots;
    size_t tick{};
    bool prepared{};
    StudioSolverMetrics metrics{};
    StudioSolverState current(bool edges)const noexcept{
        auto result=tick?clip.rows[tick-1].output:clip.initial;
        result.generation=generation;
        if(!edges){
            result.justGrabbed=result.justReleased=0;
            result.contacts.entered=result.contacts.exited=result.contacts.cancelled=0;
        }
        return result;
    }
    uint32_t rewind(StudioSolverFailure* error)noexcept{
        if(generation==UINT64_MAX)return fail(error,"Recording generation exhausted");
        ++generation;
        tick=0;
        metrics={};
        return 1;
    }
};
Cursor& cursor(void* world)noexcept{return *static_cast<Cursor*>(world);}
void* open(StudioSolverFailure* error)noexcept{
    auto* context=new(std::nothrow) Context;
    if(!context)fail(error,"Cannot allocate recording context");
    return context;
}
void close(void* context)noexcept{delete static_cast<Context*>(context);}
void* create(void* context,const StudioSolverDevice* device,const StudioSolverConfig* config,
             StudioSolverFailure* error)noexcept{
    auto& clip=*static_cast<Context*>(context);
    if(!clip||!config||!device||device->device||!clip->matches(*config)){
        fail(error,"Solver recording requires the captured CPU scene and clock");
        return nullptr;
    }
    auto* scene=new(std::nothrow) Cursor{*clip,clip->initial.generation,config->frameSlots};
    if(!scene)fail(error,"Cannot allocate recording cursor");
    return scene;
}
void destroy(void* world)noexcept{delete static_cast<Cursor*>(world);}
uint32_t reset(void* world,const StudioSolverConfig* config,StudioSolverFailure* error)noexcept{
    auto& c=cursor(world);
    if(!config||!c.clip.matches(*config))return fail(error,"Changed solver recording configuration");
    if(!c.rewind(error))return 0;
    c.slots=config->frameSlots;
    c.prepared=false;
    return 1;
}
uint32_t loop(void* world,uint32_t operation,StudioSolverFailure* error)noexcept{
    auto& c=cursor(world);
    if(operation==STUDIO_SOLVER_PREPARE)c.prepared=true;
    else if(operation==STUDIO_SOLVER_FINISH)c.prepared=false;
    else if(operation==STUDIO_SOLVER_REWIND&&c.prepared)return c.rewind(error);
    else return fail(error,"Recording loop was not prepared");
    return 1;
}
uint32_t step(void* world,const StudioSolverInput* in,StudioSolverState* output,StudioSolverFailure* error)noexcept{
    auto& c=cursor(world);
    if(!in||!output||in->slot>=c.slots)return fail(error,"Invalid recording input or slot");
    auto* receipt=in->receipt;
    if(receipt){
        *receipt={};
        receipt->receivedNs=solverTimeNs();
        receipt->generation=in->generation;
        receipt->requestedTick=in->effectiveTick;
    }
    ++c.metrics.inputBatches;
    c.metrics.inputRows+=uint64_t(in->loadCount)+in->driveCount;
    const bool accepted=in->generation==c.generation&&in->effectiveTick==c.tick+1&&
        in->topology==c.clip.initial.topology&&c.tick<c.clip.rows.size()&&c.clip.rows[c.tick].matches(*in);
    if(accepted){
        ++c.tick;
        ++c.metrics.steps;
        if(receipt){
            receipt->appliedTick=c.tick;
            receipt->appliedNs=solverTimeNs();
        }
    }else ++c.metrics.rejectedCommands;
    *output=c.current(accepted);
    if(receipt){
        receipt->feedbackTick=c.tick;
        receipt->topology=output->topology;
        receipt->feedbackNs=solverTimeNs();
    }
    return 1;
}
uint32_t publish(void* world,uint32_t slot,StudioSolverState* result,StudioSolverFailure* error)noexcept{
    if(slot>=cursor(world).slots||!result)return fail(error,"Invalid recording publication");
    *result=cursor(world).current(false);
    return 1;
}
void state(void* world,StudioSolverState* result)noexcept{*result=cursor(world).current(true);}
uint32_t body(void* world,uint32_t id,StudioSolverRigid* result,StudioSolverFailure*)noexcept{
    auto& c=cursor(world);
    if(id!=propBody||!c.clip.config.enableProp)return 0;
    *result=c.current(false).prop;
    return 1;
}
uint32_t reactions(void*,void*,uint32_t count,uint32_t,uint64_t,StudioSolverFailure* error)noexcept{
    return count?fail(error,"Recording contains no D6 reports"):0;
}
uint32_t lane(void*,uint32_t,uint32_t*)noexcept{return 0;}
void view(void*,StudioSolverView* output)noexcept{*output={};}
void metrics(void* world,StudioSolverMetrics* output)noexcept{*output=cursor(world).metrics;}
uint64_t queueCalls(void*)noexcept{return 0;}
uint32_t storage(void*,uint32_t,StudioSolverStorage*)noexcept{return 0;}
void profile(void*,StudioSolverProfile* output)noexcept{*output={};}
uint32_t intervals(void*,StudioSolverInterval*,uint32_t)noexcept{return 0;}
const StudioSolver api{
    STUDIO_SOLVER_ABI,sizeof(StudioSolver),STUDIO_SOLVER_LAYOUT,sizeof(StudioSolverDevice),
    sizeof(StudioSolverConfig),sizeof(StudioSolverInput),sizeof(StudioSolverState),sizeof(StudioSolverMetrics),
    open,close,create,destroy,reset,loop,step,publish,state,body,reactions,lane,view,metrics,queueCalls,
    storage,profile,intervals,nullptr,0
};
const StudioSolver* query(uint32_t abi,uint32_t layout)noexcept{
    return abi==STUDIO_SOLVER_ABI&&layout==STUDIO_SOLVER_LAYOUT?&api:nullptr;
}
}

PhysicsSdk recordedSolver(const PhysicsConfig& config,std::span<const PhysicsInput> commands,
                          std::span<const PhysicsState> states){
    check(config.backend==PhysicsBackend::Cpu&&std::isfinite(config.fixedDt)&&config.fixedDt>0.f&&
          !config.enablePad&&!config.enableFluid&&config.bodies.empty()&&!config.enableJointReports&&
          !config.prewarm&&!config.warmDrives&&!config.warmLoads,
          "Recording requires a CPU hand, prop or table scene");
    check(!commands.empty()&&!states.empty()&&states.size()-1==commands.size(),"Incomplete solver recording");
    const auto& first=states.front();
    check(first.generation&&first.topology&&!first.tick,"Missing initial solver state");
    auto clip=std::make_shared<Clip>();
    clip->config=config;
    clip->rows.reserve(commands.size());
    for(size_t i=0;i<states.size();++i){
        const auto& output=states[i];
        check(output.tick==i&&output.generation==first.generation&&output.topology==first.topology&&
              valid(output.hand)&&valid(output.prop)&&finite(output.contacts.handImpulse)&&
              std::isfinite(output.contacts.handTableImpulse)&&std::isfinite(output.contacts.handPropImpulse)&&
              output.output==PhysicsOutput::Interactive&&!output.gpu.buffer&&!output.gpu.bytes&&
              !output.dynamics.pad.buffer&&!output.dynamics.fluid.buffer,
              "Discontinuous or device-backed solver recording");
        if(!i){clip->initial=record<StudioSolverState>(output);continue;}
        const auto& in=commands[i-1];
        check((!in.generation||in.generation==first.generation)&&(!in.effectiveTick||in.effectiveTick==i)&&
              (!in.topology||in.topology==first.topology)&&in.reactions.empty()&&in.colliders.empty()&&
              finite(in.target)&&in.output==PhysicsOutput::Interactive&&!in.posesOnly,"Unsupported or out-of-order recording input");
        for(const auto& load:in.loads)check(config.enableProp&&load.id==propBody&&
            finite(load.force)&&finite(load.torque),"Invalid recorded prop load");
        for(const auto& drive:in.drives)check(config.enableProp&&drive.id==propBody&&
            valid({drive.position,drive.rotation,drive.linearVelocity,drive.angularVelocity})&&
            std::isfinite(drive.frequencyHz)&&std::isfinite(drive.dampingRatio)&&
            std::isfinite(drive.maxForce)&&std::isfinite(drive.maxTorque),"Invalid recorded prop drive");
        clip->rows.push_back({in.target,in.grip,in.maxContactPairs,
                              {in.loads.begin(),in.loads.end()},{in.drives.begin(),in.drives.end()},
                              record<StudioSolverState>(output)});
    }
    return PhysicsSdk(query,[&](void* context){*static_cast<Context*>(context)=std::move(clip);});
}
}
