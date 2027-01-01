// Fixed-clock renderer exercise. No dynamics, ECS or scripting runtime.
#include "stream.hpp"
#include "film.hpp"
#include <iostream>
#include <iomanip>
#include <set>

namespace pelagos {
constexpr uint32_t slots=3;
struct Row {
    Receipt receipt{};
    Pose camera{};
    double wait{},cpu{},gpu{},wall{},service{},upload{},complete{};
    uint32_t parts{},mip{};
    std::vector<double> steps;
};
void save(const fs::path& path,const json& doc){
    std::ofstream f(path,std::ios::binary);
    f<<doc.dump(2)<<'\n';
    ensure(bool(f),"Cannot save "+path.string());
}
void play(Device& device,const Plan& plan,const json& config,json& report){
    const auto folder=fs::path(config.at("output").get<std::string>());
    fs::create_directories(folder);
    const uint32_t n=config.at("frames"),warmup=config.at("warmup"),width=config.at("width"),
        height=config.at("height"),views=config.at("views"),flags=config.value("flags",0u);
    const double fps=config.at("fps"),start=config.at("start");
    const bool steps=config.value("steps",false),memory=config.value("memory",false);
    const bool freeze=config.value("freeze",false);
    const auto captures=config.value("capture",std::set<uint32_t>{});
    const auto probe=config.value("times",std::vector<double>{});
    const auto samples=n+warmup;
    ensure(fps>0&&n&&n<=1'000'000&&warmup<=10'000&&width&&height&&views>=1&&views<=2&&
           (probe.empty()||(probe.size()==n&&!warmup)),"Invalid shot");
    const auto time=[&](uint32_t i){
        return probe.empty()?start+(freeze||i<=warmup?0.:(i-warmup)/fps):probe.at(i);
    };
    auto before=Clock::now();
    Stream stream(device,plan,config.at("assets").get<std::string>(),config);
    Flight shot(stream.scene.at("shot"));
    const uint32_t seed=stream.scene.at("seed");
    auto previous=shot.sample(time(0));
    stream.start(previous);
    report["loadMs"]=ms(before);
    report["seed"]=seed;
    before=Clock::now();
    Executor renderer(device,plan,slots);
    renderer.enableTiming(steps);
    report["pipelineMs"]=ms(before);
    uint64_t used=0,blocks=0;
    auto heap=[&]{
        VmaTotalStatistics stats{};
        vmaCalculateStatistics(device.allocator,&stats);
        used=std::max<uint64_t>(used,stats.total.statistics.allocationBytes);
        blocks=std::max<uint64_t>(blocks,stats.total.statistics.blockBytes);
    };
    auto& inputs=stream.inputs;
    std::vector<std::pair<size_t,uint32_t>> histories;
    gpu::Commands init(device,device.graphQueue(),1);
    std::vector<std::unique_ptr<TextureStream>> cleared;
    ensure(init.begin(0),"No history upload slot");
    for(const auto& desc:plan.description().resources){
        if(!desc.external||!desc.name.starts_with("prev_")||!plan.findInput(desc.name))continue;
        auto h=std::make_unique<TextureStream>(device,plan,desc.name,1);
        ensure(h->record(init.graph(),1,Bytes(h->bytes())),"Cannot clear temporal history");
        histories.emplace_back(inputs.size(),plan.output(desc.name.substr(5)));
        inputs.emplace_back();
        cleared.push_back(std::move(h));
    }
    ensure(!cleared.empty(),"Expected temporal resources");
    const auto ready=init.commit("initial history");
    for(size_t i=0;i<cleared.size();i++)inputs[histories[i].first]=cleared[i]->publish(ready);
    STUDIO_VK(device.wait(ready,UINT64_MAX));
    ensure(init.retire(0),"Initial submission not retired");
    const auto port=plan.input("frame");
    const auto filmPort=plan.input("film");
    ensure(plan.description().resources.at(port).width==sizeof(Frame),"Frame ABI mismatch");
    ensure(plan.description().resources.at(filmPort).width==sizeof(FilmFrame),"Film ABI mismatch");
    WindowFilm film(width,height,seed);
    std::array<std::shared_ptr<Buffer>,slots> water;
    for(auto& buffer:water)buffer=std::make_shared<Buffer>(device.buffer(sizeof(FilmFrame),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,true));
    const auto filmIndex=inputs.size();
    inputs.emplace_back();
    std::array<std::shared_ptr<Buffer>,slots> parameters;
    for(auto& buffer:parameters)buffer=std::make_shared<Buffer>(device.buffer(sizeof(Frame),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,true));
    inputs.emplace_back();
    std::vector<Row> rows(samples);
    std::vector<std::string> names;
    if(steps)for(uint32_t i=0;i<renderer.timedStepCount();i++)names.emplace_back(plan.workName(i));
    for(auto& row:rows)row.steps.resize(names.size());
    std::ofstream movie;
    if(config.contains("movie")){
        movie.open(fs::path(config.at("movie").get<std::string>()),std::ios::binary);
        ensure(bool(movie)&&views==1,"Expected a mono raw output");
    }
    const auto capture=[&](uint32_t i){return i>=warmup&&(movie.is_open()||captures.contains(i-warmup));};
    auto epoch=Clock::now(),last=epoch;
    auto collect=[&](uint32_t i){
        auto& row=rows[i];
        if(row.complete>0)return;
        const auto r=row.receipt;
        STUDIO_VK(device.wait(r.point,60'000'000'000ull));
        row.complete=ms(epoch);
        ensure(renderer.ready(r),"Frame failed to retire");
        row.gpu=renderer.gpuMilliseconds(r).value();
        if(steps)ensure(renderer.stepMilliseconds(r,row.steps),"No pass timing");
        if(!capture(i))return;
        const auto& outputs=plan.description().outputs;
        for(uint32_t k=0;k<outputs.size();k++)if(outputs[k].readback){
            const auto bytes=renderer.read(r,k).value();
            const auto data=reinterpret_cast<const char*>(bytes.data());
            const auto& name=outputs[k].name;
            if(movie.is_open()&&name=="image"){
                ensure(bytes.size()==size_t(width)*height*4,"Video extent mismatch");
                ensure(bool(movie.write(data,bytes.size())),"Video write failed");
            }
            if(captures.contains(i-warmup)){
                std::ofstream out(folder/(std::to_string(i-warmup)+"-"+name+".bin"),std::ios::binary);
                ensure(bool(out.write(data,bytes.size())),"Capture write failed");
            }
        }
    };
    for(uint32_t i=0;i<samples;i++){
        auto& row=rows[i];
        const auto slot=i%slots;
        const auto wait=Clock::now();
        // The following consumer retains its predecessor's image. Wait for
        // both receipts before recording a new generation into that slot.
        if(i>=slots-1)collect(i-(slots-1));
        if(warmup&&i==warmup){
            collect(i-1);
            report["warmupMs"]=ms(epoch);
            last=Clock::now();
        }
        row.wait=ms(wait);
        const auto cpu=Clock::now();
        const auto& pose=row.camera=shot.sample(time(i));
        const bool reset=!i||!probe.empty();
        auto frame=shot.encode(pose,reset?pose:previous,width,height,views,i,seed,reset,flags);
        previous=pose;
        const auto update=Clock::now();
        const auto prior=stream.uploaded;
        stream.update(i,pose,shot.sample(std::min(120.,pose.t+4.)),frame,!probe.empty());
        row.service=ms(update);row.upload=double(stream.uploaded-prior);
        row.parts=stream.rig->count;row.mip=stream.shape->image.sample.firstMip;
        const auto& beads=film.sample(shot,pose.t);
        water[slot]->write(beads.data(),sizeof(FilmFrame));
        inputs[filmIndex]=hostInput(device,filmPort,water[slot],i+1);
        parameters[slot]->write(&frame,sizeof(frame));
        inputs.back()=hostInput(device,port,parameters[slot],i+1);
        if(i)for(auto [entry,out]:histories)inputs[entry]=renderer.publish(rows[i-1].receipt,out,inputs[entry].port);
        const Sample sample{1,probe.empty()?1ull:i+1ull,probe.empty()?i+1ull:1ull,pose.t};
        const auto receipt=renderer.execute(slot,inputs,stream.world,
            capture(i)?HostCopies::Requested:HostCopies::Omit,&sample);
        ensure(receipt.has_value(),"Submission rejected at "+std::to_string(i));
        row.receipt=*receipt;
        row.cpu=ms(cpu);row.wall=ms(last);last=Clock::now();
        if(memory&&(i<slots||i%30==0||i+1==samples||row.upload))heap();
    }
    for(uint32_t i=0;i<samples;i++)collect(i);
    report["elapsedMs"]=ms(epoch);
    report["measuredMs"]=report.at("elapsedMs").get<double>()-report.value("warmupMs",0.);
    stream.release();
    if(movie.is_open()){movie.close();ensure(bool(movie),"Incomplete recording");}
    const auto c=renderer.costs();
    report["graph"]={{"submissions",c.submissions},{"draws",c.draws},{"dispatches",c.dispatches},
        {"guards",c.guardDispatches},{"hierarchyReads",c.hierarchyReads},{"readback",c.resources.readbackBytes},
        {"peakBytes",c.resources.peakBytes},{"vmaPeak",used},{"blockPeak",blocks},{"inFlightSlots",slots}};
    report["stream"]={{"uploads",stream.uploaded},{"budget",stream.budget},{"peakReserved",stream.peak},
        {"fallbackFrames",stream.fallbackFrames},{"lastLevel",stream.rig->level},{"events",stream.log}};
    if(auto audit=renderer.inspection(rows.back().receipt);!audit.empty()){
        std::ofstream out(folder/"inspection.json",std::ios::binary);out<<audit<<'\n';
        ensure(bool(out),"Inspection failed");
    }
    std::ofstream csv(folder/"frames.csv",std::ios::binary);
    csv<<"frame,seconds,cpuMs,waitMs,gpuMs,intervalMs,completeMs,streamMs,uploadBytes,parts,shapeMip,altitude,range,x,y,z,rain,flash,error";
    for(auto& name:names)csv<<','<<name;
    csv<<'\n'<<std::fixed<<std::setprecision(7);
    for(uint32_t i=0;i<samples;i++){
        const auto& r=rows[i];const auto& p=r.camera;
        csv<<int(i)-int(warmup)<<','<<p.t<<','<<r.cpu<<','<<r.wait<<','<<r.gpu<<','<<r.wall<<','<<r.complete
           <<','<<r.service<<','<<r.upload<<','<<r.parts<<','<<r.mip<<','<<p.altitude<<','<<p.range
           <<','<<p.local.x<<','<<p.local.y<<','<<p.local.z<<','<<p.rain<<','<<p.flash<<','<<p.landingError;
        for(double pass:r.steps)csv<<','<<pass;
        csv<<'\n';
    }
    ensure(bool(csv),"Metrics write failed");
    std::cout<<"Renderer: "<<n<<" samples, "<<views<<" view(s), "<<n*1000./report.at("measuredMs").get<double>()
             <<" samples/s, "<<stream.uploaded<<" scene bytes\n";
}
void run(const json& config){
    const auto start=Clock::now();
    auto plan=Plan::load(config.at("plan").get<std::string>());
    json report={{"planMs",ms(start)},{"config",config}};
    DeviceBootstrap boot;
    boot.images=plan.imageFeatures();
    boot.arithmetic=plan.arithmeticFeatures();
    boot.mesh=plan.meshRequirements();
    boot.sampledImageIndexing=plan.requiresSampledImageIndexing();
    Device device;
    const auto before=Clock::now();
    device.init(boot,config.value("validate",false),UINT32_MAX,14,plan.rayRequirements().query);
    report["deviceMs"]=ms(before);
    report["device"]=device.props.deviceName;
    report["driver"]=device.props.driverVersion;
    report["api"]=device.props.apiVersion;
    report["multiviewLimit"]=device.maxMultiviewViewCount;
    report["rayQuery"]=plan.rayRequirements().query;
    report["timerNs"]=device.props.limits.timestampPeriod;
    play(device,plan,config,report);
    device.destroy();
    report["totalMs"]=ms(start);
    report["errors"]=device.validationErrors.load();
    report["warnings"]=device.validationWarnings.load();
    save(fs::path(config.at("output").get<std::string>())/"run.json",report);
    ensure(!device.validationErrors&&!device.validationWarnings,"Vulkan validation diagnostics");
}
}
int main(int argc,char** argv)try{
    std::cout<<std::unitbuf;
    if(argc!=2)throw std::runtime_error("Usage: planet.exe shot.json");
    pelagos::run(pelagos::readJson(argv[1]));
    return 0;
}catch(const std::exception& e){
    std::cerr<<"Pelagos: "<<e.what()<<'\n';return 1;
}
