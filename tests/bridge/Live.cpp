#include "LiveChecks.hpp"
#include "LiveStats.hpp"
#include "bridge/Events.hpp"
#include "bridge/PhysicsDevice.hpp"
#include "runtime/Mailbox.hpp"
#include "runtime/HostInterval.hpp"
#include <iostream>
#include <nlohmann/json.hpp>
#include <cstdio>

namespace live {
namespace c=control;
using File=const std::filesystem::path&;
using Tile=std::array<float,4>;
static_assert(sizeof(Tile)==16);

struct Engine {
    runtime::Host world;
    PhysicsConfig config;
    PhysicsProvider provider;
    std::unique_ptr<bridge::SolverSource> physics;
    std::unique_ptr<runtime::Mailbox> mailbox;
    runtime::Column key;
    std::vector<entities::Handle> owners;
    std::vector<Tile> rows;
    uint32_t port{},tick{};
    uint64_t sequence{};
    float hand{};
    std::vector<int> poses;
    Engine(Device& device,File root,File library,bool profile){
        world.load(root/"LiveWorld.ir.json",std::array{runtime::Module{"events",library}});
        key=world.column("tiles","sensor-tile",16,4096);
        auto entities=world.owners(key);
        auto data=world.records(key).data;
        ensure(entities.size()==4096&&data.size()==4096*16,"World records missing");
        owners.assign(entities.begin(),entities.end());
        rows.resize(owners.size());
        std::memcpy(rows.data(),data.data(),data.size());
        mailbox=std::make_unique<runtime::Mailbox>(world);
        for(auto& p:mailbox->ports())if(std::strcmp(reinterpret_cast<const char*>(p.name.data()),"local.fire")==0)
            port=p.port;
        ensure(port,"Missing event input");
        config.enableProfiling=profile;
        physics=std::make_unique<bridge::SolverSource>(device,provider.acquire(bridge::physicsDevice(device)),config,
            PhysicsStreamLimits{.singleReaders=4});
    }
    void step(bridge::Events& events,uint32_t frame,Row& sample){
        const auto next=frame*4/3;
        while(tick<next){
            auto t=Clock::now();
            ++tick;
            const c::Time now=c::Time(tick)*1000000/120;
            if(frame%30==1&&!sample.steps){
                c::Command command;
                command.op=c::Op::Send;command.port=port;command.ttlMs=50;command.epoch=1;command.id=frame;
                command.value.emplace().words[0]=tick;
                auto reply=mailbox->request({command,now,1},1,now);
                ensure(reply.result==c::Result::Queued,"Shutter rejected");
            }
            auto owner=mailbox->step(1,now);
            ensure(owner.version.sequence==tick&&events.observe(owner),"Wrong world clock");
            auto slot=tick*37%uint32_t(rows.size());
            auto& tile=rows[slot];
            tile[2]=1.f-tile[2]*.9f;
            world.put(key,owners[slot],std::as_bytes(std::span(&tile,1)));
            PhysicsInput input{.target=config.handStart};
            input.target.x+=.2f*std::sin(.08f*float(tick));
            input.effectiveTick=tick;
            sample.world+=ms(t);
            t=Clock::now();
            auto result=physics->advance(input);
            sample.solve+=ms(t);
            ++sample.steps;
            ensure(result.status==PhysicsCommitStatus::Published&&result.state.tick==tick,
                   "Missing solver publication");
            hand=result.state.hand.position.x;
            sequence=result.sequence;
            poses.push_back(int(std::lround(hand*1.e5f)));
        }
    }
};

// Keep the same world, edits, device pose and consumption plan in the direct
// and ECS measurements. Only the binding of the tile table changes.
struct Binding {
    Engine& engine;
    std::optional<Table> native;
    std::optional<bridge::Records> ecs;
    Binding(Device& d,Engine& e,const Plan& p,bool direct):engine(e){
        if(direct){
            native.emplace(d,p,"tiles",16,3);
            native->reserve(3);
        }else{
            ecs.emplace(d,p,"tiles",engine.world,"tiles","sensor-tile",16,3);
            ecs->reserve(3);
        }
    }
    Input take(){
        if(ecs)return std::move(ecs->sample(engine.world).value().records);
        return std::move(native->write({1,engine.tick},std::as_bytes(std::span(engine.rows))).value().records);
    }
    TransferCost costs()const{return ecs?ecs->costs():native->costs();}
};

void verifyOutputs(Session& s,uint32_t frame,Row& r){
    auto& monitor=s.decision(s.unit("monitor"));
    auto& finder=s.decision(s.unit("finder"));
    auto& meter=s.decision(s.unit("meter"));
    auto& camera=s.decision(s.unit("camera"));
    ensure(monitor.receipt&&bool(finder.receipt)==(frame%6==1)&&bool(meter.receipt)==(frame%3==1),
           "Incorrect monitor, finder or meter cadence");
    auto view=s.plan(s.unit("monitor")).input("finder");
    auto it=std::ranges::find(monitor.inputs,view,&Selection::port);
    ensure(it!=monitor.inputs.end()&&it->initial==(frame==1)&&
        (frame==1||it->sequence==(frame-2)/6*6+1),"Finder age or initial value mismatch");
    auto n=(frame-1)%30;
    ensure(bool(camera.receipt)==(n<2),"Wrong exposure cadence");
    if(camera.receipt){
        ensure(camera.sample.sequence==frame-n&&camera.iteration==n&&camera.last==(n==1),"Shutter not frozen");
        auto& input=s.plan(s.unit("camera"));
        auto film=std::ranges::find(camera.inputs,input.input("film"),&Selection::port);
        auto sum=std::ranges::find(camera.inputs,input.input("history"),&Selection::port);
        ensure(film!=camera.inputs.end()&&film->sequence==frame-n&&
            sum!=camera.inputs.end()&&sum->initial==(n==0),"History escaped its exposure");
        r.photo=n+1;
    }
}
void run(Device& d,File root,File library,std::string_view mode,std::string_view kind,uint32_t warm,uint32_t count){
    const bool direct=mode=="direct",outputs=mode=="outputs";
    const bool verify=kind=="verify",profile=verify||kind=="timing";
    ensure((direct||outputs||mode=="ecs")&&(profile||kind=="measure"||kind=="api")&&
        count&&warm<=10000&&count<=10000,"Invalid comparison");
    const uint32_t length=warm+count;
    std::vector<Row> samples(length);
    Proof proof;
    auto start=Clock::now();
    Engine engine(d,root,library,profile);
    engine.poses.reserve(length*2);
    auto& world=engine.world;
    const auto package=Session::prepare(root/((outputs?std::string("Multi"):"Single")+(verify?"Test.ir.json":".ir.json")));
    Session s(d,package);
    if(profile)s.enableTiming();
    auto front=s.unit("front");
    Binding rows(d,engine,s.plan(front),direct);
    bridge::Events events(world,s);
    std::array<HostValue,4> values{};
    std::optional<Executor> initial;
    if(outputs){
        auto seed=Plan::load(root/"Seed.ir.json");
        initial.emplace(d,seed,1);
        auto receipt=initial->execute(0).value();
        values[2].input=initial->publish(receipt,seed.output("card"),0);
        values[3].input=initial->publish(receipt,seed.output("film"),0);
        STUDIO_VK(d.wait(receipt.point,5'000'000'000ull));
    }
    std::vector<Unit> units;
    auto bind=[&]{
        units.clear();
        for(auto& name:package.units())units.push_back(s.unit(name));
        front=s.unit("front");
        values[0].source=s.source("front/poses");
        values[1].source=s.source("front/tiles");
        if(outputs){
            values[2].source=s.source("blackCard");
            values[3].source=s.source("emptyFilm");
        }
    };
    bind();
    std::vector<Costs> costs(units.size());
    auto stats=engine.physics->stream().solver().metrics();
    auto traffic=rows.costs();
    const auto loadMs=ms(start);
    HostInterval interval;
    const auto monitor=outputs?s.unit("monitor"):Unit{},meter=outputs?s.unit("meter"):Unit{};
    const auto camera=outputs?s.unit("camera"):Unit{},finder=outputs?s.unit("finder"):Unit{};
    for(uint32_t i=0;i<length;++i){
        if(i==warm)interval.begin(i);
        auto& row=samples[i];
        row.index=i;
        const uint32_t frame=i+1;
        if(verify&&frame==2){
            auto before=s.installation();
            events.replace(package);
            ensure(s.installation()!=before,"Old installation key retained");
            bind();
        }
        auto t=Clock::now();
        engine.step(events,frame,row);
        auto v=world.version();
        auto part=Clock::now();
        auto pose=engine.physics->sample(values[0].source).value();
        row.pose=ms(part);
        ensure(pose.tick==v.sequence&&pose.sample.sequence==engine.sequence&&
               std::abs(pose.sample.seconds-world.seconds())<1.e-5,"Stale solver tick");
        values[0]=std::move(pose.ports[0]);
        part=Clock::now();
        values[1].input=rows.take();
        row.adapt=ms(part);
        part=Clock::now();
        Pulse pulse{{v.world,v.generation,frame,double(frame)/90.},std::span(values).first(outputs?4:2)};
        auto decisions=events.advance(pulse);
        row.issue=ms(part);
        auto& lead=decisions[front.index];
        ensure(lead.receipt.has_value(),"No display submission");
        part=Clock::now();
        STUDIO_VK(d.wait(lead.receipt->point,5'000'000'000ull));
        row.front=ms(t);
        if(outputs)STUDIO_VK(d.wait(d.submittedPoint(),5'000'000'000ull));
        s.poll();
        row.wait=ms(part);
        row.total=ms(t);
        ensure(v==world.version(),"Renderer advanced the world");
        row.sequence=lead.sample.sequence;row.tick=v.sequence;
        for(auto& selected:lead.inputs){
            auto& value=values[selected.port==s.plan(front).input("poses")?0:1].input;
            ensure(selected.source==value.producer.origin&&selected.generation==value.producer.generation&&
                   selected.version==value.producer.version,"Different host generation");
        }
        if(outputs)verifyOutputs(s,frame,row);
        if(verify)proof.check(s,frame,engine.hand,outputs);
        for(uint32_t j=0;j<decisions.size();++j){
            auto& result=decisions[j];
            if(result.state==Delivery::Idle)continue;
            ensure(result.receipt&&result.state==Delivery::Submitted,"Lost secondary output");
            auto unit=units[j];
            if(profile){
                const auto duration=s.gpuMilliseconds(unit,*result.receipt).value();
                row.gpu+=duration;
                if(unit==front)row.frontGpu=duration;
                else if(unit.index==monitor.index)row.monitor=duration;
                else if(unit.index==meter.index)row.meter=duration;
                else if(unit.index==camera.index)row.camera=duration;
                else if(unit.index==finder.index)row.finder=duration;
                else ensure(false,"Unknown clocked output");
            }
            auto now=s.costs(unit).executor;
            row.observe(now,costs[j]);costs[j]=now;
        }
        if(!verify){
            ensure(row.read==(row.photo==2?320*180*2*8:0),"Unexpected readback traffic");
            if(row.photo==1)ensure(!s.read(camera,*s.decision(camera).receipt,s.plan(camera).output("photo")),
                                   "Stale exposure on slot reuse");
            if(row.photo==2)ensure(Proof::data(s,s.unit("camera"),"photo").size()==row.read,"Missing photo");
        }
        values[0].input={};values[1].input={};
        auto transfers=rows.costs();
        row.table=transfers.uploadedBytes-traffic.uploadedBytes;
        row.ranges=transfers.ranges-traffic.ranges;
        traffic=transfers;
        auto updated=engine.physics->stream().solver().metrics();
        row.sdk=updated.sdkSubmissions-stats.sdkSubmissions;
        row.sdkGpu=(updated.sdkGpuNanoseconds-stats.sdkGpuNanoseconds)*1.e-6;
        row.sdkWait=(updated.sdkWaitNanoseconds-stats.sdkWaitNanoseconds)*1.e-6;
        stats=updated;
    }
    interval.end(length);
    interval.report(std::cout);
    Row::save(std::span(samples).first(warm),"warmup.csv");
    Row::save(std::span(samples).subspan(warm),"samples.csv");
    auto service=engine.physics->costs();
    ensure(!stats.errors&&!stats.warnings&&service.steps==engine.tick&&service.bindings==length&&
           service.boundBytes==length*112ull&&!service.feedbackQueries&&!stats.jointBatches&&
           !traffic.busy&&traffic.publications==length,"Unexpected feedback, transfers or publication count");
    auto accepted=[&](const char* name){return outputs?s.costs(s.unit(name)).accepted:0ull;};
    VmaTotalStatistics total{};
    vmaCalculateStatistics(d.allocator,&total);
    auto& memory=total.total.statistics;
    nlohmann::json report{
        {"mode",mode},{"loadMs",loadMs},{"frames",length},{"ticks",engine.tick},{"worldSteps",world.version().sequence},
        {"tableBytes",traffic.uploadedBytes},{"tileRanges",traffic.ranges},{"boundBytes",service.boundBytes},
        {"monitor",accepted("monitor")},{"finder",accepted("finder")},{"meter",accepted("meter")},
        {"photos",accepted("camera")/2},{"events",events.signals()},{"merged",events.coalesced()},
        {"poses",assets::digest(std::as_bytes(std::span(engine.poses)))},
        {"color",proof.color},{"depth",proof.depth},{"sdkPeak",stats.sdkPeakDeviceBytes},
        {"allocationCount",memory.allocationCount},{"allocationBytes",memory.allocationBytes},{"blocks",memory.blockBytes}};
    std::ofstream file("report.json",std::ios::trunc);
    file<<report.dump(2);file.close();ensure(bool(file),"Failed to save proof");
    std::printf("live world=%u displays=%u read=%llu upload=%llu\n",engine.tick,length,service.boundBytes,traffic.uploadedBytes);
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==7,"Expected package, module, mode, kind, warmup and samples");
    studio::Device device;
    device.init({},std::string_view(argv[4])=="verify",UINT32_MAX,14);
    live::run(device,argv[1],argv[2],argv[3],argv[4],std::stoul(argv[5]),std::stoul(argv[6]));
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Vulkan validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Live: %s\n",e.what());return 1;
}
