#include "bridge/scene/CharacterSource.hpp"
#include "bridge/PhysicsDevice.hpp"
#include "bridge/Solver.hpp"
#include <glm/packing.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
using namespace studio;
using namespace studio::bridge;
using Bytes=std::span<const std::byte>;
using Pixels=std::vector<std::byte>;
constexpr unsigned width=480,height=200,plane=width*height;

template<class F>void reject(F fn){
    try{fn();}catch(const std::exception&){return;}
    throw std::runtime_error("Unexpectedly accepted invalid character input");
}
template<class T>T value(Bytes data,size_t index){
    ensure(index<data.size()/sizeof(T),"Short readback");
    T row;
    std::memcpy(&row,data.data()+index*sizeof(T),sizeof(T));
    return row;
}
glm::vec3 rgb(Bytes data,size_t i){
    auto rg=glm::unpackHalf2x16(value<uint32_t>(data,i*2));
    auto ba=glm::unpackHalf2x16(value<uint32_t>(data,i*2+1));
    ensure(std::isfinite(rg.x+rg.y+ba.x+ba.y),"Non-finite color or guide");
    return {rg.x,rg.y,ba.x};
}
struct Proof {
    Pixels color,ids,depth,normal,shadow;
    bool operator==(const Proof&)const=default;
    void compareTint(const Proof& next)const{
        ensure(ids==next.ids&&depth==next.depth&&normal==next.normal&&shadow==next.shadow,
            "A color update changed visibility or geometric guides");
        size_t changed{};
        for(size_t i=0;i<plane*2;++i){
            if(value<uint64_t>(color,i)==value<uint64_t>(next.color,i))continue;
            ensure(value<uint32_t>(ids,i)==103,"A row edit leaked into another instance");
            ++changed;
        }
        ensure(changed>100,"A live tint edit did not reach the custom response");
    }
    void coverage()const{
        ensure(ids.size()==plane*2*4&&depth.size()==ids.size()&&shadow.size()==plane*4&&
               normal.size()==ids.size()*2&&color.size()==normal.size(),"Wrong stereo attachment sizes");
        size_t blocked{};
        for(size_t i=0;i<plane;++i)blocked+=value<float>(shadow,i)<1;
        ensure(blocked>2000,"Shadow pass did not see the actors");
        std::array<double,2> centers{};
        for(size_t eye=0;eye<2;++eye){
            std::array<unsigned,3> pixels{};
            std::array<double,3> light{};
            double center{};
            for(size_t i=plane*eye;i<plane*(eye+1);++i){
                const auto id=value<uint32_t>(ids,i);
                const auto z=value<float>(depth,i);
                if(!id){ensure(z==1,"Depth-only ghost pixel");continue;}
                ensure(id>=101&&id<=103&&z>0&&z<1,"Bad object id or depth");
                const auto slot=id-101;
                const auto c=rgb(color,i),n=rgb(normal,i);
                ensure(std::abs(glm::length(n)-1)<.002,"Unnormalized surface normal");
                ++pixels[slot];
                light[slot]+=double(c.x+c.y+c.z);
                if(id==102)center+=i%width;
            }
            for(size_t j=0;j<3;++j)ensure(pixels[j]>1000&&light[j]>15,"Missing or black material");
            centers[eye]=center/pixels[1];
            std::printf("eye=%zu fragments=%u,%u,%u radiance=%.2f,%.2f,%.2f shadow=%zu\n",eye,
                pixels[0],pixels[1],pixels[2],light[0],light[1],light[2],blocked);
        }
        ensure(std::abs((centers[1]-centers[0])-9.6)<1.5,"Stereo camera or view selection lost");
    }
};
float geometry(Bytes vertices,CastView actors){
    size_t cursor{};
    float peak{};
    for(auto member:actors){
        const auto& character=*member.character;
        for(uint32_t i=0;i<character.vertices().size();++i){
            auto gpu=glm::vec3(value<glm::vec4>(vertices,4*cursor++));
            auto error=glm::distance(gpu,character.surfacePoint(i));
            ensure(std::isfinite(error),"Non-finite character position");
            peak=std::max(peak,error);
        }
    }
    std::printf("vertices=%zu CPU/GPU peak=%.9g m\n",cursor,peak);
    ensure(vertices.size()==cursor*64&&peak<.00003f,"GPU skin differs from the CPU sparse skin reference");
    return peak;
}

void plain(Device& device,const std::filesystem::path& folder,CastView actors){
    const auto file=folder/"Plain.ir.json";
    auto plan=render::Plan::load(file);
    ensure(plan.findInput("cast.base1")&&!plan.findInput("cast.data0")&&!plan.findInput("cast.data2"),
        "A basic unlit plan retained unused maps");
    auto source=std::make_unique<CharacterSource>(device,plan,"cast",actors,1);
    auto uploaded=source->costs().textureBytes;
    ensure(uploaded==2048*2048*4,"Decoded or uploaded unused maps");
    render::Executor executor(device,plan,1);
    auto page=source->sample(actors,1).value();
    // A failed replacement cannot revoke a publication already leased by
    // another consumer. Even destroying the adapter must leave it usable.
    auto stale=plan.description();
    stale.resources.at(plan.input("cast.world")).width+=16;
    auto larger=render::Plan::compile(std::move(stale),file);
    reject([&]{CharacterSource invalid(device,larger,"cast",actors,1,source.get());});
    CharacterSource next(device,plan,"cast",actors,1,source.get());
    const auto retained=next.costs();
    ensure(!retained.submissions&&!retained.staticBytes&&!retained.textureBytes&&
           retained.retainedStaticBytes==source->costs().staticBytes&&retained.retainedTextureBytes==uploaded,
           "A compatible cast replacement rebuilt fixed resources");
    for(size_t i=0;i<source->fixed().size();++i){
        auto& before=source->fixed()[i];
        auto& after=next.fixed()[i];
        ensure(before.lease==after.lease&&before.port==after.port&&
               before.producer.origin==after.producer.origin&&before.producer.generation==after.producer.generation&&
               before.producer.ready.timeline==after.producer.ready.timeline&&
               before.producer.ready.value==after.producer.ready.value,"Lost the retained publication");
    }
    auto later=next.sample(actors,2).value();
    ensure(later.pose.version.world!=page.pose.version.world&&
           later.pose.paletteAllocation!=page.pose.paletteAllocation&&
           later.pose.weightAllocation!=page.pose.weightAllocation&&!source->sample(actors,3),
           "A replacement reused held animation storage");
    source.reset();
    auto receipt=executor.execute(0,page.inputs).value();
    STUDIO_VK(device.wait(receipt.point,10'000'000'000ull));
    ensure(executor.ready(receipt),"Unretired unlit actor");
    auto pixels=executor.read(receipt,plan.output("color")).value();
    size_t colored{};
    for(size_t i=0;i<pixels.size()/8;++i)colored+=glm::length(rgb(pixels,i))>.01f;
    ensure(colored>1000,"Culled base texture or invisible actor");
    const Pixels expected(pixels.begin(),pixels.end());
    CharacterSource partial(device,plan,"cast",actors,1,&next,{.jointWorld=true});
    auto fresh=partial.sample(actors,2).value();
    ensure(partial.needsAnimation()&&!partial.costs().paletteBytes&&!fresh.pose.paletteAllocation&&
           fresh.pose.weightAllocation&&!partial.sample(actors,3),"Lost partial animation ownership");
    // A held publication from the previous native source can supply the
    // missing matrices, even with all its other resources still on loan.
    reject([&]{(void)executor.execute(0,fresh.inputs);});
    auto matrix=std::ranges::find(later.inputs,plan.input("cast.jointWorld"),&render::Input::port);
    ensure(matrix!=later.inputs.end(),"Missing native animation source");
    fresh.inputs.push_back(*matrix);
    auto borrowed=executor.execute(0,fresh.inputs).value();
    STUDIO_VK(device.wait(borrowed.point,10'000'000'000ull));
    auto actual=executor.read(borrowed,plan.output("color")).value();
    ensure(std::ranges::equal(expected,actual),"Delegated palette changed the final image");
    CharacterSource delegated(device,plan,"cast",actors,1,&partial,{true,true});
    auto frame=delegated.motion(actors,3).value();
    ensure(!delegated.needsAnimation()&&!frame.pose.paletteAllocation&&!frame.pose.weightAllocation&&
           !frame.pose.weightBytes&&frame.inputs().size()==1&&!delegated.motion(actors,4),
           "Allocated or published duplicate motion inputs");
    std::printf("plain pixels=%zu activeMapBytes=%llu\n",colored,uploaded);
}
void run(Device& device,const std::filesystem::path& folder,const std::filesystem::path& model){
    PhysicsProvider provider;
    PhysicsConfig config;
    SolverSource solver(device,provider.acquire(physicsDevice(device)),config);
    render::Session session(device,folder/"Mixed.ir.json");
    const auto unit=session.unit("actors");
    const auto& plan=session.plan(unit);
    ensure(plan.findInput("cast.rest")==plan.input("cast.rest")&&!plan.findInput("unusedMotion"),
        "Active and declared but culled inputs are indistinguishable");
    reject([&]{(void)plan.input("unusedMotion");});
    reject([&]{(void)plan.findInput("cast.rset");});
    reject([&]{(void)plan.findInput("cast.vertices");});
    Character a;
    a.load(model);
    auto b=Character::instantiate(a.imported());
    const std::array<CastMember,2> actors{{{&a,0},{&b,0}}};
    plain(device,folder,actors);
    auto wrong=actors;
    wrong[1].source=1;
    reject([&]{CharacterSource invalid(device,plan,"wrong",actors);});
    reject([&]{CharacterSource invalid(device,plan,"cast",actors,0);});
    CharacterSource source(device,plan,"cast",actors,2);
    reject([&]{source.sample(wrong,1);});
    const auto cold=source.costs();
    ensure(cold.textureBytes==3*2048*2048*4&&cold.stagingPeak<=a.vertices().size()*sizeof(CharacterVertex)&&
           cold.staticBytes<2*a.vertices().size()*sizeof(CharacterVertex),"Duplicated actor assets or staging");
    {
        auto first=source.sample(actors,1).value();
        auto second=source.sample(actors,2).value();
        ensure(first.pose.paletteAllocation!=second.pose.paletteAllocation&&
            first.pose.weightAllocation!=second.pose.weightAllocation&&!source.sample(actors,3),
            "Held animation storage recycled");
    }

    runtime::Host world;
    world.load(folder/"World.ir.json");
    Records ecs(device,plan,"tint",world,"tint","actor-tint-linear-v1",16,1);
    render::Table native(device,plan,"tint",16,1);
    const auto left=world.entity("cast","left"),center=world.entity("cast","center"),right=world.entity("cast","right");
    std::array<glm::vec4,3> tint{glm::vec4(1),glm::vec4(1),glm::vec4(1)};
    auto put=[&](auto owner,size_t row){
        world.put(ecs.column(),owner,std::as_bytes(std::span{tint}.subspan(row,1)));
    };
    put(left,0);put(center,1);put(right,2);
    const auto control=session.source("actors/tint"),pose=session.source("actors/poses");
    uint64_t display{},pipelines{};
    auto draw=[&](const CharacterPage& page,const SolverFrame& frame,const PhysicsState& state,
                  render::Input input,bool checkGeometry){
        std::vector<render::HostValue> values;
        for(const auto& item:page.inputs){
            const auto& name=plan.description().resources.at(item.port).name;
            values.push_back({session.source("actors/"+name),item});
        }
        values.push_back(frame.ports[0]);
        values.push_back({control,std::move(input)});
        session.advance({{13,1,++display,frame.sample.seconds},values});
        const auto& decision=session.decision(unit);
        ensure(decision.state==render::Delivery::Submitted&&decision.receipt,"Character graph not submitted");
        const auto receipt=*decision.receipt;
        STUDIO_VK(device.wait(receipt.point,10'000'000'000ull));
        session.poll();
        auto read=[&](const char* name){return session.read(unit,receipt,plan.output(name)).value();};
        const auto table=read("instances");
        ensure(table.size()==3*128,"Unexpected instance packing");
        bool moved{};
        for(size_t i=0;i<3;++i){
            auto id=value<uint32_t>(table,32*i+29);
            if(id==102){
                moved=true;
                ensure(std::abs(value<float>(table,32*i+3)-(.4f+state.hand.position.x))<.00001f,
                    "Live GPU hand pose did not drive the instance");
            }
        }
        ensure(moved,"Solver-driven instance missing");
        if(checkGeometry)geometry(read("vertices"),actors);
        auto copy=[&](const char* name){
            const auto data=read(name);
            return Pixels(data.begin(),data.end());
        };
        const auto cost=session.costs(unit).executor;
        if(!pipelines)pipelines=cost.pipelineBuilds;
        ensure(pipelines&&pipelines==cost.pipelineBuilds&&cost.draws==9*display&&cost.dispatches==2*display&&
            cost.submissions==display,"Rebuilt pipelines, missing work or extra submissions");
        return Proof{copy("color"),copy("id"),copy("depth"),copy("normal"),copy("shadow")};
    };
    Proof last;
    for(uint64_t tick=1;tick<=3;++tick){
        const auto s=solver.advance({.target=config.handStart+glm::vec3(.03f*float(tick),0,0),.effectiveTick=tick});
        ensure(s.status==PhysicsCommitStatus::Published&&s.state.tick==tick,"Physics step not published");
        auto frame=solver.sample(pose).value();
        auto current=solver.stream().latest();
        ensure(current&&frame.ports[0].input.view.handle==current->buffers[PhysicsSample::Pose].buffer&&
            frame.ports[0].input.producer.ready.value==current->ready.value,"Copied or stale physics publication");
        CharacterPose p{};
        p.time=.23f*float(tick);
        p.rightTarget={-.32f,.8f+.2f*float(tick),.28f};
        p.rightWeight=1;
        auto morph=a.morphWeights();
        std::fill(morph.begin(),morph.end(),0.f);
        ensure(!morph.empty(),"No sparse shape fixture");
        morph.front()=.2f*float(tick);
        p.morphValues=morph;
        a.update(p);
        p.time=1.8f-p.time;
        p.morphValues={};
        p.yaw=-.45f;
        p.rightWeight=0;
        b.update(p);
        auto page=source.sample(actors,tick+2).value();
        ensure(page.pose.displayVersion==tick+2&&page.pose.version.sequence==tick+2&&
               (page.pose.flags&2),"Dropped animation publication or unbatched actor");
        world.step();
        auto host=native.write({1,tick},std::as_bytes(std::span{tint})).value();
        auto reference=draw(page,frame,s.state,host.records,true);
        auto equivalent=draw(page,frame,s.state,ecs.sample(world).value().records,false);
        ensure(equivalent==reference,"Native and ECS readback differ");
        if(tick==1){
            reference.coverage();
            tint[2]=glm::vec4(.03f,.09f,.7f,1.f);
            put(right,2);
            auto edited=draw(page,frame,s.state,ecs.sample(world).value().records,false);
            reference.compareTint(edited);
        }else ensure(last.depth!=reference.depth,"New animation did not reach the depth pass");
        last=std::move(reference);
    }
    auto totals=source.costs();
    auto solve=solver.costs();
    auto edits=ecs.costs();
    ensure(totals.staticBytes==cold.staticBytes&&totals.textureBytes==cold.textureBytes&&
        totals.submissions==cold.submissions&&totals.frames==5&&totals.blocked==1&&
        totals.paletteBytes==5*2*a.skinMatrices().size()*sizeof(glm::mat4)&&totals.weightBytes>0,
        "Unexpected publication work");
    ensure(solve.steps==3&&solve.bindings==3&&!solve.feedbackQueries&&!solve.transfer.uploadedBytes&&
        edits.uploadedBytes==64&&native.costs().uploadedBytes==64,"Extra feedback, host copy or table update");
    std::printf("frames=%llu pipelines=%llu static=%llu texture=%llu staging=%llu uploads=%llu "
        "poses=%llu palette=%llu weights=%llu uniforms=%llu tint=%llu solverCopies=%llu\n",
        display,pipelines,cold.staticBytes,cold.textureBytes,cold.stagingPeak,cold.submissions,totals.frames,
        totals.paletteBytes,totals.weightBytes,totals.uniformBytes,edits.uploadedBytes,solve.transfer.uploadedBytes);
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==3,"Expected test plans and an imported character");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    run(device,argv[1],argv[2]);
    device.destroy();
    studio::ensure(!device.validationWarnings&&!device.validationErrors,"Validation diagnostics in mixed scene");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
