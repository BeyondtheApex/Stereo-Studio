#include "../Measure.hpp"
#include <array>
#include <cmath>
#include <cstring>

namespace {
using namespace studio;
using namespace studio::render;
using namespace studio::render::test;
using namespace std::filesystem;
using Pixel=std::array<float,4>;
constexpr uint32_t width=96,height=48;
template<class F> void reject(F test,const char* reason){
    try{test();}catch(const std::exception& e){
        std::cout<<"rejected="<<reason<<" "<<e.what()<<'\n';
        return;
    }
    throw std::runtime_error(std::string("Expected rejection: ")+reason);
}
Pixel leaf(float x,float y){
    float u=(x+.875f)/.75f,v=(y+.75f)/1.5f;
    if(u<=0||u>=1||v<=0||v>=1||(int(4*u)+int(4*v))%2==0)return {};
    return {7,.5f+.125f*u+.25f*v,.5f,1};
}
Pixel expected(float x,float y,bool raster){
    const auto dx=x-.5f,delta=.0625f-dx*dx-y*y;
    if(!raster&&delta>0)
        return {51,.25f+.125f*(dx*2+.5f)+.25f*(y*2+.5f),.5f-std::sqrt(delta),leaf(x-1,y)[3]};
    return leaf(x,y);
}
struct Subject {
    Plan plan;
    Executor render;
    Subject(Device&,PipelineCache& cache,Plan p):plan(std::move(p)),render(cache,plan,2){}
    Receipt record(uint32_t i,bool read){
        return render.execute(i%2,{},{},read?HostCopies::Requested:HostCopies::Omit).value();
    }
    void check(Device& d){
        std::array samples{record(0,true),record(1,true)};
        uint32_t leaves{},spheres{},shadows{};
        for(const auto& receipt:samples){
            STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
            ensure(render.ready(receipt),"Trace group timed out");
            for(const auto& out:plan.description().outputs){
                auto bytes=render.read(receipt,plan.output(out.name)).value();
                bool raster=out.name=="guide";
                ensure(bytes.size()==width*height*sizeof(Pixel),"Garden extent");
                for(uint32_t i=0;i<width*height;++i){
                    auto x=(i%width+.5f)*2/width-1,y=(i/width+.5f)*2/height-1;
                    auto ref=expected(x,y,raster);
                    Pixel got;
                    std::memcpy(&got,bytes.data()+sizeof(Pixel)*i,sizeof(Pixel));
                    for(uint32_t j=0;j<4;++j)if(!(std::abs(ref[j]-got[j])<.00001f)){
                        std::cerr<<out.name<<" x="<<x<<" y="<<y<<" channel="<<j<<" expected="<<ref[j]
                                 <<" got="<<got[j]<<'\n';
                        throw std::runtime_error("Coverage, tint, shadow or procedural intersection mismatch");
                    }
                    if(!raster){
                        leaves+=got[0]==7;
                        spheres+=got[0]==51;
                        shadows+=got[0]==51&&got[3]==1;
                    }
                }
            }
        }
        const auto cost=render.costs();
        if(plan.rayRequirements().trace)
            ensure(leaves&&spheres&&shadows&&shadows<spheres&&cost.traces==2&&cost.hierarchyBuilds==1&&
                   cost.hierarchyReads==1&&cost.shaderTableBytes,"Missing visibility samples or SBT");
        else ensure(!cost.traces&&!cost.hierarchyBuilds&&!cost.shaderTableBytes,"Fallback used trace resources");
        std::cout<<"slots=2 leaf_hits="<<leaves<<" sphere_hits="<<spheres<<" shadow="<<shadows
                 <<" sbt="<<cost.shaderTableBytes<<" stack="<<cost.maxTraceStackBytes<<'\n';
    }
};
void check(Device& d,const path& root,Plan plan,bool supported){
    PipelineCache cache(d);
    auto from=[&](const char* name){return Plan::load(root/name);};
    if(!supported){
        reject([&]{Executor e(cache,plan);},"off");
        Subject raster(d,cache,from("Raster.ir.json"));
        raster.check(d);
        return;
    }
    auto& limits=d.raySupport->traceLimits;
    auto lower=[&](uint32_t& field,uint32_t value,const char* reason){
        const auto reference=field;
        field=value;
        reject([&]{Executor e(cache,plan);},reason);
        field=reference;
    };
    lower(limits.maxRayRecursionDepth,1,"depth");
    lower(limits.maxRayHitAttributeSize,4,"attributes");
    lower(limits.maxShaderGroupStride,1,"stride");
    Subject material(d,cache,plan);
    material.check(d);
    for(auto* name:{"sbt.ir.json","stack.ir.json"})
        reject([&]{Executor e(cache,from(name));},name);
    Subject inlined(d,cache,from("Inline.ir.json"));
    inlined.check(d);
    Subject cached(d,cache,plan);
    ensure(cached.render.costs().pipelineHits==2,"Pipeline cache dropped grouped stages");
    cached.check(d);
}
}
int main(int argc,char** argv)try{
    ensure(argc==3||argc==4,"Expected plan and verification or timing mode");
    auto start=Clock::now();
    auto plan=Plan::load(argv[1]);
    auto load=elapsed(start);
    const std::string_view mode=argv[2];
    if(mode=="--check")return 0;
    const bool off=mode=="--off",verify=off||mode=="--validate";
    DeviceBootstrap boot;
    boot.rayTracing=!off;
    Device d;
    d.init(boot,verify,UINT32_MAX,14);
    const bool enabled=d.graphQueue().rayTracingPipeline;
    const bool supported=enabled&&d.raySupport->traceLimits.maxRayRecursionDepth>=2;
    if(verify)check(d,path(argv[1]).parent_path(),std::move(plan),supported);
    else if(supported){
        ensure(argc==4&&(mode=="--time"||mode=="--ticks"),"Expected timing mode and frame count");
        measure<Subject>(d,std::move(plan),uint32_t(std::stoul(argv[3])),load,mode=="--ticks");
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Group validation diagnostics");
    return supported||off?0:77;
}catch(const std::exception& e){std::cerr<<"Garden: "<<e.what()<<'\n';return 1;}
