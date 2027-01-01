#include "SolverStep.hpp"
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace studio::runtime {
namespace {
static_assert(sizeof(StudioControlTarget)==24&&sizeof(StudioMotionSample)==64);
void require(bool ok,const char* why){
    if(!ok)throw std::invalid_argument(why);
}
bool finite(glm::vec3 p){
    return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);
}
template<class T>
auto bytes(const T& x){return std::as_bytes(std::span{&x,1});}
int64_t nanoseconds(uint64_t tick,uint32_t rate){
    // Integer division rounds each absolute timestamp independently.
    constexpr uint64_t second=1'000'000'000;
    const uint64_t fraction=(tick%rate)*second/rate;
    require(tick/rate<=(INT64_MAX-fraction)/second,"Runtime solver timestamp exhausted");
    return int64_t((tick/rate)*second+fraction);
}
}

SolverStep::SolverStep(Host& h,SolverBinding ports,PhysicsProvider& provider,
                       PhysicsConfig config,PhysicsStreamLimits limits)
    :host(h),owner(ports.owner),
     command(host.column(ports.command,STUDIO_CONTROL_FORMAT,sizeof(StudioControlTarget),1)),
     observed(host.column(ports.observed,STUDIO_MOTION_FORMAT,sizeof(StudioMotionSample),1)),
     current(host.version()){
    require(!current.sequence,"Attach the solver before the first Runtime tick");
    require(config.backend==PhysicsBackend::Cpu&&config.fixedDt==1.f/host.fixedHz(),
            "Expected a CPU solver at the Runtime fixed rate");
    if(!ports.feedback.empty())feedback=host.input(ports.feedback,STUDIO_MOTION_FORMAT,sizeof(StudioMotionSample));
    checkBinding();
    // Cold validation precedes module resolution and device selection.
    stream=std::make_unique<SimulationStream>(provider.acquire({}),PhysicsDevice{},std::move(config),limits);
}
void SolverStep::checkBinding()const{
    require(host.version()==current&&host.alive(owner),"Stale Runtime solver binding or clock");
    for(auto key:{command,observed}){
        auto owners=host.owners(key);
        require(owners.empty()||owners.front()==owner,"Solver column occupied by a different owner");
        require(host.records(key).version.sequence<UINT64_MAX,"Runtime solver column exhausted");
    }
    require(!feedback||!host.pending(*feedback),"Runtime solver feedback input is occupied");
}
PhysicsInput SolverStep::control(const Host& host,std::string_view name,uint32_t capacity,
                                 uint32_t row,entities::Handle source,uint64_t tick){
    auto key=host.column(name,STUDIO_CONTROL_FORMAT,sizeof(StudioControlTarget),capacity);
    auto owners=host.owners(key);
    require(row<owners.size()&&owners[row]==source&&host.alive(source),"Wrong solver target row or owner");
    StudioControlTarget target{};
    std::memcpy(&target,host.records(key).data.data()+size_t(row)*sizeof(target),sizeof(target));
    glm::vec3 p{target.position[0],target.position[1],target.position[2]};
    require(tick&&target.tick==tick&&target.grip<=1&&finite(p),"Invalid Runtime solver target");
    return {.target=p,.grip=target.grip!=0,.effectiveTick=tick};
}
SolverResult SolverStep::advance(entities::Handle actor,PhysicsInput input){
    if(input.receipt)*input.receipt={};
    checkBinding();
    require(!publishing,"Solver recovery requires a new world");
    const uint64_t tick=current.sequence+1;
    if(!tick||actor!=owner||input.effectiveTick!=tick||!finite(input.target)||
       input.output!=PhysicsOutput::Interactive||input.posesOnly)
        return {{PhysicsCommitStatus::Rejected}};
    const auto timestamp=feedback?nanoseconds(tick,host.fixedHz()):0;
    SolverResult result{stream->step(input)};
    if(result.physics.status!=PhysicsCommitStatus::Published)return result;
    // A provider or host fault after a committed tick cannot be retried.
    publishing=true;
    const auto& state=result.physics.state;
    require(state.tick==tick&&state.generation&&state.topology,"Unexpected solver publication");
    const auto hand=state.hand.position,prop=state.prop.position;
    const auto& c=state.contacts;
    StudioControlTarget target{tick,{input.target.x,input.target.y,input.target.z},input.grip};
    StudioMotionSample motion{state.tick,state.generation,state.topology,
        {hand.x,hand.y,hand.z},{prop.x,prop.y,prop.z},c.handTableImpulse,c.valid,c.entered,c.exited};
    host.put(command,owner,bytes(target));
    host.put(observed,owner,bytes(motion));
    if(feedback){
        const StudioMark mark{owner,tick};
        require(host.post(*feedback,bytes(motion),std::span{&mark,1},timestamp),"Failed to publish solver feedback");
    }
    result.runtime=host.step();
    current=result.runtime.version;
    publishing=false;
    return result;
}

} // namespace studio::runtime
