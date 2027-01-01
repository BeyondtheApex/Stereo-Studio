#include "renderer/Plan.hpp"
#include "renderer/Table.hpp"
#include "standard/Acceleration.hpp"
#include "gpu/Device.hpp"
#include "../../QueueGate.hpp"
#include <array>
#include "../Measure.hpp"
#include <cmath>
#include <cstring>
#include <iostream>

namespace {
using namespace studio;
using namespace studio::render;
using namespace std::filesystem;
using namespace studio::render::test;
template<class F> void reject(F test){
    try{test();}catch(const std::exception&){return;}
    throw std::runtime_error("Expected rejection");
}
using Pixel=std::array<float,4>;
constexpr uint32_t width=128,height=64;
float tilt(uint32_t frame){return (int(frame%5)-2)/32.f;}
Pixel expected(float x,float y,float offset,bool cut){
    const auto u=(x-.03125f)/.375f+.5f,v=y/.6875f+.5f;
    if(u>0&&u<1&&v>0&&v<1&&(!cut||u+v<1))return {91*16+3,x,y,.25f+v*offset};
    const auto s=(x+(x<0?.375f:-.375f))/.625f+.5f,t=y/1.1875f+.5f;
    if(s>0&&s<1&&t>0&&t<1){
        float material=(s+t<1)==(x<0)?1.f:2.f;
        return {(x<0?7:31)*16+material,x,y,.75f+t*offset};
    }
    return {};
}
struct Subject {
    Plan plan;
    Table joints;
    Executor render;
    bool cut;
    Subject(Device& d,PipelineCache& cache,Plan p,bool cut=false):
        plan(std::move(p)),joints(d,plan,"joints",48,2),render(cache,plan,2),cut(cut){}
    Receipt record(uint32_t frame,bool read){
        std::array<float,24> pose{1,0,0,0,0,1,0,0,0,0,1,0,
                                 1,0,0,0,0,1,0,0,0,0,1,tilt(frame)};
        auto input=joints.write({1,frame+1},std::as_bytes(std::span(pose))).value();
        return render.execute(frame%2,std::span(&input.records,1),{},
                              read?HostCopies::Requested:HostCopies::Omit).value();
    }
    void check(Device& d,Receipt sample,uint32_t frame){
        STUDIO_VK(d.wait(sample.point,10'000'000'000ull));
        ensure(render.ready(sample),"Pending shape submission");
        for(const auto& out:plan.description().outputs){
            auto bytes=render.read(sample,plan.output(out.name)).value();
            ensure(bytes.size()==width*height*sizeof(Pixel),"Shape extent");
            for(uint32_t i=0;i<width*height;++i){
                const auto x=(i%width+.5f)*2/width-1,y=(i/width+.5f)*2/height-1;
                auto ref=expected(x,y,tilt(frame),cut);
                Pixel pixel;
                std::memcpy(&pixel,bytes.data()+i*sizeof(Pixel),sizeof(Pixel));
                for(size_t k=0;k<4;++k)if(!(std::abs(ref[k]-pixel[k])<.000005f)){
                    std::cerr<<out.name<<" frame="<<frame<<" x="<<x<<" y="<<y<<" channel="<<k
                             <<" got="<<pixel[k]<<" expected="<<ref[k]<<'\n';
                    throw std::runtime_error("Visibility, position or material mismatch");
                }
            }
        }
    }
};
void inspect(Device& d,const path& root,Plan program){
    auto load=[&](const char* file){return Plan::load(root/file);};
    const auto& ir=program.description();
    const auto& rows=ir.resources.at(8).initial.value();
    const auto& build=std::get<wire::RenderBuild>(ir.steps.at(4).value);
    const std::array meshes{0u,0u,1u,1u,2u};
    auto mask=[](const auto&){return 255;};
    auto converted=standard::rayInstances(rows,mask,meshes);
    ensure(converted.size()==build.instances.size(),"Missing native material sections");
    for(size_t i=0;i<converted.size();++i){
        const auto& item=build.instances[i];
        ensure(converted[i].instanceCustomIndex==item.id&&item.mesh==meshes[i]&&
               !std::memcmp(&converted[i].transform,item.transform.data(),sizeof(converted[i].transform)),
               "Instance table differs from native geometry mapping");
    }
    reject([&]{standard::rayInstances(rows);});
    reject([&]{standard::rayInstances(rows,mask,std::span(meshes).first(4));});
    auto moved=rows;
    moved[2*32+3]=0;
    reject([&]{standard::rayInstances(moved,mask,meshes);});
    for(const auto* file:{"storage.ir.json","scratch.ir.json"})
        reject([&]{Executor over(d,load(file),2);});
    PipelineCache cache(d);
    Subject old(d,cache,std::move(program));
    for(uint32_t i=0;i<6;i+=2){
        auto a=old.record(i,true),b=old.record(i+1,true);
        old.check(d,a,i);old.check(d,b,i+1);
    }
    auto costs=old.render.costs();
    ensure(costs.hierarchyBuilds==4&&costs.hierarchyUpdates==2&&costs.hierarchyBytes&&
           costs.hierarchyScratchBytes&&costs.submissions==6,"Slot rebuild policy");
    gpu::test::QueueGate gate(d);
    gate.hold();
    auto last=old.record(6,true);
    gate.afterSubmit();
    Subject changed(d,cache,load("Cut.ir.json"),true);
    auto first=changed.record(0,true);
    ensure(!old.render.ready(last)&&!changed.render.ready(first),"Replacement drained live work");
    gate.release();
    old.check(d,last,6);
    changed.check(d,first,0);
    auto update=old.record(7,true);
    old.check(d,update,7);
    Subject rebuild(d,cache,load("Rebuild.ir.json"));
    for(uint32_t i=0;i<4;++i)rebuild.check(d,rebuild.record(i,true),i);
    ensure(rebuild.render.costs().hierarchyBuilds==4&&!rebuild.render.costs().hierarchyUpdates,"Forced rebuild");
    std::cout<<"blas=3 instances=5 slots=2 views=1 pixels="<<width*height
             <<" samples=13 builds=4 updates=2 replacements=1 AS_bytes="<<costs.hierarchyBytes
             <<" scratch_bytes="<<costs.hierarchyScratchBytes<<'\n';
}
}
int main(int argc,char** argv)try{
    ensure(argc==3||argc==4,"Expected plan and --check, --validate, --off, --time or --ticks");
    auto start=Clock::now();
    auto plan=Plan::load(argv[1]);
    auto load=elapsed(start);
    const std::string_view action=argv[2];
    if(action=="--check")return 0;
    const bool off=action=="--off",validate=action=="--validate";
    Device d;
    d.init({},validate||off,UINT32_MAX,14,!off);
    const bool supported=d.graphQueue().rayQuery;
    if(!supported){
        reject([&]{Executor e(d,plan);});
        PipelineCache cache(d);
        Subject raster(d,cache,Plan::load(path(argv[1]).parent_path()/"Raster.ir.json"));
        raster.check(d,raster.record(0,true),0);
    }else if(validate)inspect(d,path(argv[1]).parent_path(),std::move(plan));
    else{
        ensure(argc==4&&(action=="--time"||action=="--ticks"),"Expected --time or --ticks and frame count");
        measure<Subject>(d,std::move(plan),uint32_t(std::stoul(argv[3])),load,action=="--ticks");
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Shape validation diagnostics");
    return supported||off?0:77;
}catch(const std::exception& e){std::cerr<<"Shapes: "<<e.what()<<'\n';return 1;}
