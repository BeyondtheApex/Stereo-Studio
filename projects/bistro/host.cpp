// Standalone offline player. No scene shading or camera animation runs on the CPU.
// Each input file supplies pre-baked per-frame parameters and the renderer plan.
#include "assets.hpp"
#include <iomanip>
#include <set>

namespace bench {
constexpr uint32_t slots=3;
struct Row {
    Receipt receipt{};
    double external{},cpu{},wait{},gpu{},interval{},wall{};
    std::vector<double> passes;
    bool done{};
};
struct Heap {
    uint64_t blocks{},used{},driver{};
    bool budget{};
    explicit Heap(Device& device){
        uint32_t count=0;
        STUDIO_VK(vkEnumerateDeviceExtensionProperties(device.gpu,nullptr,&count,nullptr));
        std::vector<VkExtensionProperties> exts(count);
        STUDIO_VK(vkEnumerateDeviceExtensionProperties(device.gpu,nullptr,&count,exts.data()));
        for(auto& ext:exts)budget|=std::string_view(ext.extensionName)==VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    }
    void update(Device& d){
        VmaTotalStatistics stats{};
        vmaCalculateStatistics(d.allocator,&stats);
        blocks=std::max<uint64_t>(blocks,stats.total.statistics.blockBytes);
        used=std::max<uint64_t>(used,stats.total.statistics.allocationBytes);
        if(!budget)return;
        VkPhysicalDeviceMemoryBudgetPropertiesEXT values{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,&values};
        vkGetPhysicalDeviceMemoryProperties2(d.gpu,&props);
        uint64_t sum=0;
        for(uint32_t i=0;i<props.memoryProperties.memoryHeapCount;i++)
            if(props.memoryProperties.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)sum+=values.heapUsage[i];
        driver=std::max(driver,sum);
    }
};

void play(Device& d,const Plan& plan,const json& config,json& report){
    const auto output=fs::path(config.at("output").get<std::string>());
    const auto n=config.at("frames").get<uint32_t>();
    const auto fps=config.value("fps",60.0);
    const auto diagnostics=plan.diagnostics();
    const auto passTimes=config.value("steps",false)||diagnostics.timing;
    const auto metrics=config.value("memory",false);
    const auto grabs=config.value("capture",std::set<uint32_t>{});
    ensure(n&&fps>0,"Empty sequence");
    fs::create_directories(output);
    Heap heap(d);
    auto t=Clock::now();
    Executor executor(d,plan,slots);
    executor.enableTiming(passTimes);
    report["pipelineMs"]=ms(t);
    Assets assets(d,plan);
    if(config.contains("assets"))
        assets.load(config.at("assets").get<std::string>(),config.at("source").get<std::string>(),
                    config.value("compact",false));
    if(metrics)heap.update(d);
    std::cout<<"upload "<<assets.uploadMs<<" ms, "<<assets.uploaded<<" bytes, hierarchy "<<assets.asMs<<" ms\n";
    report["uploadMs"]=assets.uploadMs;report["uploadBytes"]=assets.uploaded;
    report["textureBytes"]=assets.textureBytes;report["buildMs"]=assets.asMs;
    report["hierarchyBytes"]=assets.asBytes;report["scratchBytes"]=assets.scratch;
    report["hierarchyBuildBytes"]=assets.asBuildBytes;report["compactionMs"]=assets.compactMs;
    std::vector<std::byte> frames;
    std::array<std::shared_ptr<Buffer>,slots> params;
    uint32_t port=0,stride=0;
    if(config.contains("parameters")){
        port=plan.input("frame");stride=assets.resource(port).width;
        frames.resize(size_t(n)*stride);
        readInto(config.at("parameters").get<std::string>(),frames.data(),frames.size());
        for(auto& b:params){
            b=std::make_shared<Buffer>(d.buffer(stride,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,true));
            if(diagnostics.labels)d.debugName(*b,assets.resource(port).name.c_str());
        }
        assets.inputs.emplace_back();
    }
    std::vector<Row> rows(n);
    std::vector<std::string> keys;
    if(passTimes)for(uint32_t i=0;i<executor.timedStepCount();i++)keys.emplace_back(plan.workName(i));
    for(auto& row:rows)row.passes.resize(keys.size());
    std::cout<<"live passes "<<plan.workCount()<<", history "<<assets.history.size()<<", slots "<<slots<<'\n';
    auto collect=[&](uint32_t index){
        auto& row=rows[index];
        if(row.done)return;
        auto r=row.receipt;
        STUDIO_VK(d.wait(r.point,60'000'000'000ull));
        ensure(executor.ready(r),"Invalid submission");
        row.gpu=executor.gpuMilliseconds(r).value();
        row.external=executor.externalMilliseconds(r).value_or(0.);
        if(passTimes)ensure(executor.stepMilliseconds(r,row.passes),"Missing pass timestamps");
        row.done=true;
        if(grabs.contains(index)){
            const auto& outputs=plan.description().outputs;
            for(uint32_t i=0;i<outputs.size();i++)if(outputs[i].readback){
                auto pixels=executor.read(r,i).value();
                auto file=output/(std::to_string(index)+"-"+outputs[i].name+".bin");
                std::ofstream stream(file,std::ios::binary);
                ensure(bool(stream.write(reinterpret_cast<const char*>(pixels.data()),pixels.size())),"Capture write failed");
            }
        }
    };
    auto started=Clock::now(),last=started;
    const auto epoch=config.value("epoch",1u);
    const auto cut=config.value("cut",n);
    for(uint32_t frame=0;frame<n;frame++){
        auto& row=rows[frame];
        const uint32_t slot=frame%slots;
        auto wait=Clock::now();
        // A previous-frame consumer owns its inputs until it retires too.
        if(frame>=slots-1)collect(frame-(slots-1));
        row.wait=ms(wait);
        auto cpu=Clock::now();
        if(stride){
            auto& buf=params[slot];
            buf->write(frames.data()+size_t(frame)*stride,stride);
            assets.inputs.back()=bufferInput(d,port,buf,frame+1,true);
        }
        if(frame)for(auto [entry,outputId]:assets.history){
            auto& input=assets.inputs.at(entry);
            input=executor.publish(rows[frame-1].receipt,outputId,input.port);
        }
        Sample sample{1,epoch+uint64_t(frame>=cut),frame+1-(frame>=cut?cut:0),frame/fps};
        auto result=executor.execute(slot,assets.inputs,assets.acceleration,
            grabs.contains(frame)?HostCopies::Requested:HostCopies::Omit,&sample);
        ensure(bool(result),"Frame not admitted at "+std::to_string(frame));
        row.receipt=*result;row.cpu=ms(cpu);row.interval=ms(last);row.wall=ms(started);last=Clock::now();
        if(metrics&&(frame<4||frame%30==0||frame+1==n))heap.update(d);
        if(frame==0&&config.value("firstFrame",false)){
            collect(0);
            report["firstFrameMs"]=ms(started);
        }
    }
    for(uint32_t i=0;i<n;i++)collect(i);
    report["elapsedMs"]=ms(started);
    if(auto snapshot=executor.inspection(rows.back().receipt);!snapshot.empty()){
        std::ofstream out(output/"inspection.json",std::ios::binary);
        out<<snapshot<<'\n';
        out.close();
        ensure(bool(out),"Inspection write failed");
        report["inspection"]={{"file","inspection.json"},{"frame",n-1}};
    }
    const auto costs=executor.costs();
    report["gpu"]={{"submissions",costs.submissions},{"draws",costs.draws},{"dispatches",costs.dispatches},
        {"guardBuilds",costs.guardBuilds},{"guardDispatches",costs.guardDispatches},{"hierarchyReads",costs.hierarchyReads},
        {"descriptorWrites",costs.descriptorWrites},{"lateWrites",costs.lateDescriptorWrites},
        {"graphPeak",costs.resources.peakBytes},{"hostCopies",costs.resources.readbackBytes},
        {"vmaUsed",heap.used},{"vmaBlocks",heap.blocks},{"driverLocal",heap.driver},{"budgetSupported",heap.budget}};
    const auto& ext=costs.extensions;
    report["external"]={{"sharedBytes",ext.importedBytes},{"privateBytes",ext.persistentBytes},{"queueSubmissions",ext.queueSubmissions},{"gpuWaits",ext.gpuWaits},{"calls",ext.calls},{"submitted",ext.submitted},{"resets",ext.resets},{"loadNs",ext.loadNs},
        {"createNs",ext.createNs},{"cancelled",ext.cancelled},{"historyBarriers",ext.historyBarriers}};
    std::ofstream csv(output/"frames.csv");
    csv<<std::fixed<<std::setprecision(6)<<"frame,submitMs,waitMs,gpuMs,intervalMs,elapsedMs,externalMs";
    for(auto& key:keys)csv<<','<<key;
    csv<<'\n';
    for(uint32_t i=0;i<n;i++){
        auto& row=rows[i];
        csv<<i<<','<<row.cpu<<','<<row.wait<<','<<row.gpu<<','<<row.interval<<','<<row.wall<<','<<row.external;
        for(auto v:row.passes)csv<<','<<v;
        csv<<'\n';
    }
    ensure(bool(csv),"Frame metrics write failed");
    std::cout<<"frames "<<n<<", last "<<rows.back().gpu<<" ms, external calls "<<ext.calls<<'\n';
}

void run(const json& config){
    const auto start=Clock::now();
    auto plan=Plan::load(config.at("plan").get<std::string>());
    json report={{"planMs",ms(start)},{"config",config}};
    DeviceBootstrap boot;
    boot.images=plan.imageFeatures();
    boot.arithmetic=plan.arithmeticFeatures();
    boot.sampledImageIndexing=plan.requiresSampledImageIndexing();
    boot.mesh=plan.meshRequirements();
    Device device;
    const auto before=Clock::now();
    device.init(boot,config.value("validate",false),UINT32_MAX,14,plan.rayRequirements().query);
    report["deviceMs"]=ms(before);
    report["adapter"]=device.props.deviceName;
    report["arithmetic"]={{"float16",device.arithmetic.float16},{"int16",device.arithmetic.int16}};
    report["driverVersion"]=device.props.driverVersion;
    report["apiVersion"]=device.props.apiVersion;
    report["multiviewLimit"]=device.maxMultiviewViewCount;
    report["timestampNs"]=device.props.limits.timestampPeriod;
    std::cout<<"adapter "<<device.props.deviceName<<'\n';
    play(device,plan,config,report);
    device.destroy();
    report["totalMs"]=ms(start);
    report["errors"]=device.validationErrors.load();
    report["warnings"]=device.validationWarnings.load();
    std::ofstream out(fs::path(config.at("output").get<std::string>())/"run.json");
    out<<report.dump(2)<<'\n';
    ensure(!device.validationErrors&&!device.validationWarnings,"Validation diagnostics");
}
}
int main(int argc,char** argv)try{
    std::cout<<std::unitbuf;
    if(argc!=2)throw std::invalid_argument("Usage: bistro.exe run-config.json");
    bench::run(bench::read(argv[1]));
    return 0;
}catch(const std::exception& e){
    std::cerr<<"Player: "<<e.what()<<'\n';return 1;
}
