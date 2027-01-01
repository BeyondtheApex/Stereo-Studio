#include "bridge/scene/CharacterSource.hpp"
#include "bridge/PhysicsDevice.hpp"
#include "bridge/Solver.hpp"
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace {
using namespace studio;
using namespace studio::bridge;
using Clock=std::chrono::steady_clock;
double ms(Clock::duration delta){return std::chrono::duration<double,std::milli>(delta).count();}
struct Trial {double tint{},record{},gpu{},complete{};};
struct Pair {double animation{},publish{};std::array<Trial,2> trials;};
constexpr uint32_t warm=8,count=65;

void compare(Device& device,const std::filesystem::path& folder,const std::filesystem::path& model,bool same,bool reverse){
    PhysicsProvider provider;
    PhysicsConfig config;
    SolverSource solver(device,provider.acquire(physicsDevice(device)),config);
    render::Session graph(device,folder/"Timed.ir.json");
    const auto unit=graph.unit("actors");
    const auto& plan=graph.plan(unit);
    for(const auto& output:plan.description().outputs)ensure(!output.readback,"Readback enabled during timing");
    graph.enableTiming();
    Character a;
    a.load(model);
    auto b=Character::instantiate(a.imported());
    const std::array<CastMember,2> actors{{{&a,0},{&b,0}}};
    CharacterSource source(device,plan,"cast",actors,2);
    const auto cold=source.costs();
    runtime::Host world;
    world.load(folder/"World.ir.json");
    Records ecs(device,plan,"tint",world,"tint","actor-tint-linear-v1",16,1);
    render::Table native(device,plan,"tint",16,1);
    render::Table repeat(device,plan,"tint",16,1);
    const auto left=world.entity("cast","left"),center=world.entity("cast","center"),right=world.entity("cast","right");
    std::array<glm::vec4,3> tint{glm::vec4(1),glm::vec4(1),glm::vec4(1)};
    auto put=[&](auto owner,size_t row){
        world.put(ecs.column(),owner,std::as_bytes(std::span{tint}.subspan(row,1)));
    };
    put(left,0);put(center,1);put(right,2);
    const auto control=graph.source("actors/tint"),pose=graph.source("actors/poses");
    std::vector<render::Source> ports(plan.description().resources.size());
    for(uint32_t i=0;i<ports.size();++i){
        const auto& slot=plan.description().resources[i];
        if(slot.external&&plan.findInput(slot.name))ports[i]=graph.source("actors/"+slot.name);
    }
    std::vector<render::HostValue> values;
    values.reserve(ports.size());
    std::array<Pair,count> times{};
    render::Costs frozen{};
    const auto read=[&]{return graph.costs(unit).executor;};
    for(uint32_t i=0;i<warm+count;++i){
        if(i==warm)frozen=read();
        const uint64_t tick=i+1;
        auto commit=solver.advance({.target=config.handStart+glm::vec3(.08f*std::sin(.1f*i),0,0),.effectiveTick=tick});
        ensure(commit.status==PhysicsCommitStatus::Published&&commit.state.tick==tick,"Stale solver publication");
        auto frame=solver.sample(pose).value();
        if(const auto ready=frame.ports[0].input.producer.ready)
            STUDIO_VK(ready.wait(device.dev,10'000'000'000ull));
        world.step();
        tint[2].r=(i%2)?.25f:.75f;
        Pair pair{};
        const auto start=Clock::now();
        CharacterPose next{};
        next.time=float(frame.sample.seconds);
        next.rightTarget={-.32f,.92f+.25f*std::sin(.07f*i),.28f};
        next.rightWeight=1;
        a.update(next);
        next.time=1.8f-next.time;
        next.yaw=-.45f;
        next.rightWeight=0;
        b.update(next);
        const auto updated=Clock::now();
        auto page=source.sample(actors,tick).value();
        ensure(page.pose.displayVersion==tick,"Wrong actor publication");
        for(const auto& entry:page.inputs)values.push_back({ports[entry.port],entry});
        values.push_back(frame.ports[0]);
        const auto bound=Clock::now();
        pair.animation=ms(updated-start);
        pair.publish=ms(bound-updated);
        for(uint32_t turn=0;turn<2;++turn){
            const auto side=(i+turn+unsigned(reverse))%2;
            const auto begin=Clock::now();
            if(side&&!same)put(right,2);
            auto row=side&&!same?ecs.sample(world):(side?repeat:native).write({1,tick},std::as_bytes(std::span{tint}));
            values.push_back({control,std::move(row.value().records)});
            const auto prepared=Clock::now();
            graph.advance({{13,1,2*i+turn+1,frame.sample.seconds},values});
            auto receipt=graph.decision(unit).receipt.value();
            const auto submitted=Clock::now();
            STUDIO_VK(device.wait(receipt.point,10'000'000'000ull));
            graph.poll();
            const auto completed=Clock::now();
            pair.trials[side]={ms(prepared-begin),ms(submitted-prepared),
                graph.gpuMilliseconds(unit,receipt).value(),ms(completed-begin)};
            values.pop_back();
        }
        values.clear();
        if(i>=warm)times[i-warm]=pair;
    }
    const auto cost=read();
    const auto hot=source.costs();
    const auto input=solver.costs();
    const auto candidate=same?repeat.costs():ecs.costs();
    constexpr uint64_t expected=2*(count+warm),edited=48+(count+warm-1)*16;
    ensure(cost.submissions==expected&&cost.draws==9*expected&&cost.dispatches==2*expected&&
        !cost.resources.readbackBytes&&cost.pipelineBuilds==frozen.pipelineBuilds&&
        cost.resources.allocations==frozen.resources.allocations&&cost.resources.uploadBytes==frozen.resources.uploadBytes,
        "Timed work differs or changed after warm-up");
    ensure(cold.staticBytes==hot.staticBytes&&cold.textureBytes==hot.textureBytes&&cold.submissions==hot.submissions&&
        hot.frames==count+warm&&!hot.blocked&&input.steps==hot.frames&&input.bindings==hot.frames&&
        !input.transfer.uploadedBytes&&native.costs().uploadedBytes==edited&&candidate.uploadedBytes==edited,
        "Host copies, stalls, reupload or different tint traffic");
    std::printf("budget %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",
        cost.submissions,cost.draws,cost.dispatches,cost.pipelineBuilds,cost.resources.allocations,
        cost.resources.allocatedBytes,cost.resources.peakBytes,cost.resources.uploadBytes,cost.resources.readbackBytes,
        hot.paletteBytes,hot.weightBytes,hot.uniformBytes,native.costs().uploadedBytes,candidate.uploadedBytes,
        input.transfer.uploadedBytes);
    for(size_t i=0;i<times.size();++i){
        const auto& p=times[i];
        const auto& a=p.trials[0];const auto& b=p.trials[1];
        std::printf("pair %zu %.9f %.9f %.9f %.9f %.9f %.9f %.9f %.9f %.9f %.9f\n",i,
            p.animation,p.publish,a.tint,a.record,a.gpu,a.complete,b.tint,b.record,b.gpu,b.complete);
    }
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==5,"Expected plan directory, character, trial and order");
    const std::string_view trial=argv[3],order=argv[4];
    studio::ensure((trial=="AA"||trial=="AB")&&(order=="first"||order=="reverse"),"Unknown trial or order");
    std::printf("trial %s %s\n",argv[3],argv[4]);
    studio::Device device;
    device.init({},false,UINT32_MAX,14);
    compare(device,argv[1],argv[2],trial=="AA",order=="reverse");
    device.destroy();
    studio::ensure(!device.validationWarnings&&!device.validationErrors,"Unexpected Vulkan diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
