#include "Solver.hpp"
#include "PhysicsDevice.hpp"
#include "PhysicsImports.hpp"
#include "PhysicsLayout.hpp"
#include <type_traits>
#include <glm/geometric.hpp>
#include <algorithm>
#include <chrono>
#include <unordered_set>
#include <stdexcept>

namespace studio::bridge {
namespace {
using Clock=std::chrono::steady_clock;
uint64_t elapsed(Clock::time_point start){
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
}
void check(bool valid,const char* message){
    if(!valid)throw std::invalid_argument(message);
}

struct FeedbackPath {
    runtime::Host& world;
    Records records;
    std::vector<entities::Handle> owners;
    std::vector<JointReaction> joints,pending;
    resources::Version expected{};
    uint64_t sequence{},requested{};

    FeedbackPath(Device& device,const render::Plan& plan,runtime::Host& host,
            std::span<const SolverJoint> requested,uint32_t pages,std::string_view port)
        :world(host),records(device,plan,port,host,"solverFeedback","solver-reactions-v1",
                             sizeof(SolverFeedback),pages){
        auto rows=world.records(records.column());
        check(rows.data.empty(),"solverFeedback requires an empty, dedicated ECS column");
        expected=rows.version;
        owners.reserve(requested.size());
        joints.reserve(requested.size());
        std::unordered_set<uint64_t> keys;
        for(const auto& request:requested){
            check(world.alive(request.owner)&&keys.insert(request.owner.key).second,
                  "Invalid or duplicate solverFeedback owner");
            check((request.source==JointSource::HandDrive&&request.id==noBody)||
                  request.source==JointSource::Grip||
                  (request.source==JointSource::BodyDrive&&request.id!=noBody),
                  "Invalid solver feedback joint");
            owners.push_back(request.owner);
            joints.push_back({request.source,request.id});
        }
        pending=joints;
    }

    void validate()const{
        check(world.records(records.column()).version==expected,"The solverFeedback column has a different writer");
        for(auto h:owners)check(world.alive(h),"Stale solverFeedback owner");
    }

    std::optional<render::TableView> sample(const PhysicsSample& selected,SolverCosts& costs,bool profile){
        const auto key=records.column();
        check(world.records(key).version==expected,"The solverFeedback column has a different writer");
        // There is no solver impulse before the first step. Publish the
        // initial row with observed=false, without issuing a joint query.
        const bool initial=!selected.state.tick&&!requested;
        check(initial||selected.sequence==requested,"No solver feedback requested for this tick");
        if(selected.sequence!=sequence){
            for(auto h:owners)check(world.alive(h),"Stale solverFeedback owner");
            for(const auto& joint:joints)
                check(!joint.observed||(joint.generation==selected.state.generation&&joint.tick==selected.state.tick),
                      "Joint reaction and solver publication refer to different samples");
            for(size_t i=0;i<joints.size();++i){
                auto& joint=joints[i];
                SolverFeedback value{glm::length(joint.force),glm::length(joint.torque),joint.bodyId,
                                     joint.observed,selected.state.generation,selected.state.tick};
                world.put(key,owners[i],std::as_bytes(std::span{&value,1}));
            }
            expected=world.records(key).version;
            sequence=selected.sequence;
            costs.feedbackRows+=joints.size();
        }
        const auto begin=profile?Clock::now():Clock::time_point{};
        auto result=records.sample(world);
        if(profile&&result)costs.tableNs+=elapsed(begin);
        return result;
    }
};
}

struct SolverSource::State {
    Device& device;
    const double dt;
    const bool reports,profile;
    SimulationStream stream;
    SolverCosts counters{};
    std::unique_ptr<FeedbackPath> feedback;
    std::weak_ptr<const void> retained;
    uint64_t sequence{};
    State(Device& d,const PhysicsSdk& provider,PhysicsConfig config,PhysicsStreamLimits limits)
        :device(d),dt(config.fixedDt),reports(config.enableJointReports),profile(config.enableProfiling),
         stream(provider,physicsDevice(d),std::move(config),limits){}
};

SolverSource::SolverSource(Device& d,const PhysicsSdk& provider,PhysicsConfig config,PhysicsStreamLimits limits)
    :state_(std::make_unique<State>(d,provider,std::move(config),limits)){}
SolverSource::~SolverSource()=default;

void SolverSource::bindFeedback(const render::Plan& plan,runtime::Host& world,
                                std::span<const SolverJoint> joints,uint32_t pages,std::string_view name){
    auto& s=*state_;
    check(s.reports,"Requested feedback on a solver without joint reports");
    check(!s.feedback&&!joints.empty(),"Missing or duplicate solver feedback binding");
    auto port=plan.input(name);
    auto width=plan.description().resources[port].width;
    check(width>=joints.size()*sizeof(SolverFeedback),"Wrong feedback port width");
    s.feedback=std::make_unique<FeedbackPath>(s.device,plan,world,joints,pages,name);
}

void SolverSource::reserveFeedback(uint32_t pages){
    auto& s=*state_;
    check(bool(s.feedback),"Missing solver feedback binding");
    const auto begin=s.profile?Clock::now():Clock::time_point{};
    s.feedback->records.reserve(pages);
    if(s.profile)s.counters.reserveNs+=elapsed(begin);
}

PhysicsCommit SolverSource::advance(PhysicsInput command,bool feedback){
    auto& s=*state_;
    if(feedback){
        check(s.feedback&&command.reactions.empty()&&command.output!=PhysicsOutput::AdvanceOnly,
              "Feedback requires an exclusive joint binding and a published solver step");
        s.feedback->validate();
        command.reactions=s.feedback->pending;
    }
    auto result=s.stream.step(command);
    if(result.status==PhysicsCommitStatus::Published||result.status==PhysicsCommitStatus::Advanced){
        ++s.counters.steps;
        if(feedback){
            s.feedback->joints.swap(s.feedback->pending);
            s.feedback->requested=result.sequence;
            ++s.counters.feedbackQueries;
        }
    }
    return result;
}

std::optional<SolverFrame> SolverSource::sample(render::Source poses,std::optional<render::Source> feedback){
    return collect<SolverFrame>(poses,feedback,nullptr);
}
std::optional<SolverSurfaceFrame> SolverSource::sample(render::Source poses,std::optional<render::Source> feedback,
                                                       const SolverSurfaces& surfaces){
    return collect<SolverSurfaceFrame>(poses,feedback,&surfaces);
}

template<class Frame> std::optional<Frame> SolverSource::collect(render::Source poses,
        std::optional<render::Source> feedback,const SolverSurfaces* surfaces){
    auto& s=*state_;
    const auto start=s.profile?Clock::now():Clock::time_point{};
    check(poses.owner&&(!feedback||(poses.owner==feedback->owner&&poses!=*feedback)),
          "Invalid solver source keys");
    check(!feedback||s.feedback,"Missing solver feedback binding");
    auto read=s.stream.latest();
    if(!read||read->state.tick!=s.stream.solver().state().tick)return {};
    const auto& sample=*read;
    const auto buffer=solverBuffer(sample,PhysicsSample::Pose,"poses");
    Frame frame;
    constexpr bool dynamic=std::is_same_v<Frame,SolverSurfaceFrame>;
    struct Channel { render::Source key;SolverBuffer buffer; };
    std::array<Channel,dynamic?2:0> extra;
    uint32_t channels{};
    if constexpr(dynamic){
        check(surfaces->deformable||surfaces->fluid,"Missing surface request");
        auto add=[&](const SolverSurface& input,PhysicsSample::Buffer kind,const char* name){
            auto key=input.source;
            check(key.owner==poses.owner&&key!=poses&&(!feedback||key!=*feedback)&&
                  (!channels||key!=extra[0].key),"Invalid or duplicate solver surface key");
            const auto view=solverBuffer(sample,kind,name);
            const auto count=physicsElements(sample.state,kind);
            check(count&&input.count==count&&view.view.bytes==VkDeviceSize(count)*physicsLayout(kind).strideBytes&&
                  (view.view.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT),"Solver surface layout or count mismatch");
            extra[channels++]={key,view};
            return count;
        };
        if(surfaces->deformable)
            frame.deformableCount=add(*surfaces->deformable,PhysicsSample::Pad,"deformable");
        if(surfaces->fluid)
            frame.fluidCount=add(*surfaces->fluid,PhysicsSample::Fluid,"fluid");
    }
    frame.tick=sample.state.tick;
    frame.topology=sample.state.topology;
    frame.sample={sample.world,sample.state.generation,sample.sequence,frame.tick*s.dt};
    uint64_t feedbackNs{};
    if(feedback){
        const auto begin=s.profile?Clock::now():Clock::time_point{};
        auto result=s.feedback->sample(sample,s.counters,s.profile);
        if(!result)return {};
        frame.ports[1]={*feedback,std::move(result->records)};
        if(s.profile)feedbackNs=elapsed(begin);
    }
    auto lease=s.sequence==sample.sequence?s.retained.lock():std::shared_ptr<const void>{};
    if(!lease){
        lease=std::make_shared<PhysicsRead>(std::move(read));
        ++s.counters.leases;
        s.retained=lease;
        s.sequence=sample.sequence;
    }
    frame.ports[0]={poses,deviceInput(0,buffer.view,buffer.producer,
                                    buffer.version,std::move(lease),render::Select::Submitted)};
    frame.count=feedback?2:1;
    if constexpr(dynamic){
        for(uint32_t i=0;i<channels;++i){
            const auto& [key,b]=extra[i];
            frame.ports[frame.count++]={key,deviceInput(0,b.view,b.producer,b.version,
                                                    frame.ports[0].input.lease,render::Select::Submitted)};
            ++s.counters.surfaceBindings;
            s.counters.surfaceBytes+=b.view.bytes;
        }
    }
    ++s.counters.bindings;
    s.counters.boundBytes+=buffer.view.bytes;
    if(s.profile){
        const auto duration=elapsed(start);
        s.counters.sampleNs+=duration;
        s.counters.feedbackNs+=feedbackNs;
        s.counters.maxSampleNs=std::max(s.counters.maxSampleNs,duration);
    }
    return frame;
}

SolverCosts SolverSource::costs()const{
    auto result=state_->counters;
    if(state_->feedback)result.transfer=state_->feedback->records.costs();
    return result;
}
const SimulationStream& SolverSource::stream()const noexcept{return state_->stream;}
}
