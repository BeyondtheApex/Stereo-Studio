#include "bridge/SceneShaders.hpp"
#include "bridge/ScenePorts.hpp"
#include "renderer/Plan.hpp"
#include "gpu/Device.hpp"
#include "Recording.hpp"
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace {
using namespace studio;
using namespace wire;
using namespace render;
using bridge::SceneShaders;
namespace ports=studio::bridge::ports;
using Path=std::filesystem::path;
template<class F> void reject(F f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Accepted invalid scene template binding");
}
void check(Device& device,PipelineCache& cache,const Plan& plan,bool compute){
    Executor exec(cache,plan,1);
    const auto receipt=exec.execute(0).value();
    STUDIO_VK(device.wait(receipt.point,10'000'000'000ull));
    ensure(exec.ready(receipt),"Template execution failed");
    auto data=exec.read(receipt,0).value();
    const size_t n=compute?19:32;
    ensure(data.size()==n*4,"Template output size");
    for(size_t i=0;i<n;++i){
        uint32_t value;
        std::memcpy(&value,data.data()+i*4,4);
        ensure(value==(compute?i*3+7:0xff0000ffu),"Template output mismatch");
    }
}
void compare(Device& device,const SceneShaders& shaders,const Path& folder,bool compute){
    const auto direct=Plan::load(folder/(compute?"Compute.ir.json":"Stream.ir.json"));
    auto ir=direct.description();
    if(compute){
        const RenderSlice x{0,0,0,76},y{1,0,0,76};
        const std::array<uint32_t,2> params{3,7};
        auto& call=std::get<RenderDispatch>(ir.steps.front().value);
        reject([&]{shaders.bind("apply",{{"values",x}},params);});
        reject([&]{shaders.bind("apply",{{"values",x},{"values",x},{"result",y}},params);});
        reject([&]{shaders.bind("apply",{{"result",y},{"values",x}});});
        auto shader=shaders.bind("apply",{{"result",y},{"unused",x},{"values",x}},params);
        ensure(shader==call.kernel,"Bound resource names or constants differ");
        call.kernel=std::move(shader);
    }else{
        for(auto& step:ir.steps){
            auto& draw=std::get<RenderDraw>(step.value);
            auto stream=shaders.stream("streamVertex",draw.stream->view);
            auto vertex=shaders.bind("streamVertex",{}),fragment=shaders.bind("streamPixel",{});
            ensure(vertex==draw.vertex&&fragment==draw.fragment,"Bound stage mismatch");
            draw.stream=std::move(stream);
            draw.vertex=std::move(vertex);draw.fragment=std::move(fragment);
        }
    }
    const auto bound=Plan::compile(std::move(ir),shaders.document());
    PipelineCache cache(device);
    check(device,cache,direct,compute);
    check(device,cache,bound,compute);
    ensure(cache.size()==1,"Equivalent template compiled a separate pipeline");
}
void checkPorts(const SceneShaders& lib,std::string_view name){
    auto shader=lib.shader(name);
    ensure(ports::accepts(name,shader),"Generated signature rejected "+std::string(name));
    auto bad=[&](auto change){
        auto changed=shader;
        change(changed);
        ensure(!ports::accepts(name,changed),"Invalid scene signature accepted "+std::string(name));
    };
    bad([](auto& s){s.entry+="_renamed";});
    bad([](auto& s){s.stage=s.stage==RenderStage::Compute?RenderStage::Fragment:RenderStage::Compute;});
    bad([](auto& s){s.constants.push_back(0);});
    for(auto& arg:shader.args){
        ensure(ports::accepts(name,arg),"Rejected valid argument");
        ensure(arg.access==RenderAccess::Sampler||arg.binding<ports::count,"Bad parameter count");
        auto copy=arg;
        ++copy.binding;
        ensure(!ports::accepts(name,copy),"Changed slot accepted");
        copy=arg;
        copy.access=copy.access==RenderAccess::Read?RenderAccess::Write:RenderAccess::Read;
        ensure(!ports::accepts(name,copy),"Wrong access accepted");
        copy=arg;
        copy.sampler=copy.sampler==RenderSampler::ShadowLE?RenderSampler::LinearClamp:RenderSampler::ShadowLE;
        ensure(!ports::accepts(name,copy),"Wrong sampler accepted");
    }
    if(!shader.args.empty()){
        bad([](auto& s){s.args.push_back(s.args.back());});
        bad([](auto& s){s.args.back().acceleration=0;});
        if(name=="skin")bad([](auto& s){s.args.pop_back();});
    }
    if(name=="skinPressure")ensure(shader.entry=="skin","Native entry alias not exercised");
    if(name=="integrateExposure"){
        auto arg=std::ranges::find(shader.args,"accumulated",&RenderArgument::name);
        ensure(arg!=shader.args.end()&&arg->access==RenderAccess::Update,"Exposure update missing");
    }
    if(name=="surfacePixel"){
        const RenderArgument source{"sourceImage",ports::sourceImage,RenderAccess::Sample};
        ensure(ports::accepts("emissionPixel",source)&&!ports::accepts(name,source),
            "Cross-program alias accepted");
    }
    if(name.starts_with("filter_")){
        shader.args.clear();shader.constants.clear();
        ensure(ports::accepts(name,shader),"Optimized filter rejected");
        for(const char* malformed:{"filter_","filter_bad$name","unknown"}){
            shader.entry=malformed;
            ensure(!ports::accepts(malformed,shader),"Invalid filter alias accepted");
        }
    }
}
}
int main(int argc,char** argv)try{
    if(argc>=4&&std::string_view(argv[1])=="--ports"){
        const SceneShaders lib(argv[2]);
        ensure(lib.size()==static_cast<size_t>(argc-3),"Missing scene entry");
        for(int i=3;i<argc;++i)checkPorts(lib,argv[i]);
        std::printf("Accepted %zu reflected scene interfaces and rejected mutations\n",lib.size());
        return 0;
    }
    ensure(argc==2||argc==3,"Expected template directory");
    const SceneShaders shaders(argv[1]);
    if(argc==2)return 0;
    reject([&]{shaders.shader("missing");});
    reject([&]{shaders.stream("streamPixel",{});});
    auto& probe=shaders.shader("probe");
    ensure(probe.args.back().sampler==RenderSampler::ShadowLE,"Sampler choice missing");
    Device device;
    device.init({},true,UINT32_MAX,14);
    compare(device,shaders,argv[2],true);
    compare(device,shaders,argv[2],false);
    embedded::recording(device,shaders,argv[2]);
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Template validation diagnostics");
    std::puts("Native template binding matched SDK programs and GPU output");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Templates. %s\n",e.what());return 1;
}
