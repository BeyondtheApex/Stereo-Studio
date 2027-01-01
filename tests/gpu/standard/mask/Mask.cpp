#include "../Pixels.hpp"
#include "../../trace/Measure.hpp"
#include <array>

namespace {
using namespace studio;
using namespace studio::render;
using namespace studio::render::test;
using std::filesystem::path;
constexpr int width=128,height=64;
struct Point {
    uint32_t id{};
    float depth=1,alpha=1;
};
Point expected(int x,int y){
    // Pixel centers never coincide with an edge, texel or clip boundary.
    if(x>=0&&x<width&&y>=16&&y<48){
        const int panel=x/32,local=x%32-2;
        if(local>=0&&local<28){
            constexpr float opacity[]{0,64.f/255,128.f/255,1};
            const auto value=opacity[(local/7+(y-16)/8)%4];
            const auto alpha=value*(panel%2?.5f:1.f)*(panel<2?1.f:.5f);
            if(alpha>=(panel%2?.25f:.5f))return {uint32_t(11+panel),.25f,alpha};
        }
    }
    if(x>=0&&x<64&&y>=8&&y<56)return {45,.75f,1};
    return {};
}

struct Subject {
    Plan plan;
    Executor render;
    Subject(Device&,PipelineCache& cache,Plan p):plan(std::move(p)),render(cache,plan,2){}
    Receipt record(uint32_t i,bool read){
        return render.execute(i%2,{},{},read?HostCopies::Requested:HostCopies::Omit).value();
    }
    void check(Device& d){
        const auto r=plan.rayRequirements();
        const bool rays=r.query||r.trace;
        const std::array slots{record(0,true),record(1,true)};
        for(const auto& receipt:slots){
            STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
            ensure(render.ready(receipt),"Masked scene timed out");
            auto read=[&](const char* name){return render.read(receipt,plan.output(name)).value();};
            auto ids=read("id"),depth=read("depth"),shadow=read("shadow"),color=read("color");
            auto hits=rays?read("hits"):Bytes{};
            constexpr int layer=width*height;
            const auto views=int(ids.size()/(4*layer));
            ensure(views>=1&&views<=3&&ids.size()==size_t(4*layer*views)&&depth.size()==ids.size()&&
                color.size()==ids.size()*2&&shadow.size()==layer*4&&(!rays||hits.size()==ids.size()),
                "Invalid output size");
            std::array<unsigned,4> panels{};
            unsigned uncovered{},behind{},empty{};
            for(int i=0;i<layer;++i){
                const int x=i%width,y=i/width;
                ensure(at<float>(shadow,i)==expected(x,y).depth,"Shadow coverage mismatch");
                for(int view=0;view<views;++view){
                    const auto pixel=view*layer+i;
                    const int shift=views==1?0:views==2?4*view-2:2*view-2;
                    const auto want=expected(x-shift,y);
                    const auto id=at<uint32_t>(ids,pixel),ray=rays?at<uint32_t>(hits,pixel):id;
                    if(id!=want.id||ray!=want.id||at<float>(depth,pixel)!=want.depth||
                       std::abs(channel(color,pixel,3)-want.alpha)>.001f){
                        std::cerr<<"mask pixel="<<x<<","<<y<<" view="<<view<<" expected="<<want.id
                                 <<" depth="<<at<float>(depth,pixel)<<" raster="<<id<<" ray="<<ray
                                 <<" alpha="<<channel(color,pixel,3)<<"/"<<want.alpha<<'\n';
                        throw std::runtime_error("Masked surface mismatch");
                    }
                    if(id>=11&&id<=14)++panels[id-11];
                    if(id==45)++behind;
                    if(id==0)++empty;
                    if(y>=16&&y<48&&x-shift>=0&&x-shift<width&&
                       (x-shift)%32>=2&&(x-shift)%32<30&&(id==0||id==45))++uncovered;
                }
            }
            ensure(behind&&empty&&uncovered&&panels[0]==panels[1]&&panels[0]==2*panels[2]&&
                panels[2]==panels[3]&&panels[3]>0,"Insufficient coverage cases");
            std::cout<<"checked="<<layer*views<<" layers="<<views<<" solid="<<behind<<" holes="<<uncovered
                     <<" empty="<<empty<<" thresholds="<<panels[0]<<","<<panels[1]<<","<<panels[2]<<","<<panels[3]<<'\n';
        }
        const auto c=render.costs();
        ensure(c.draws==12&&c.traces==(r.trace?2:0)&&c.dispatches==(r.query?2:0)&&
            c.hierarchyBuilds==(rays?1:0),"Missing raster or ray probes");
    }
};
}
int main(int argc,char** argv)try{
    ensure(argc>=3,"Expected plan and mode");
    const auto start=Clock::now();
    auto plan=Plan::load(argv[1]);
    const auto load=elapsed(start);
    const std::string_view mode=argv[2];
    if(mode=="--check")return 0;
    const bool off=mode=="--off",verify=off||mode=="--validate";
    const auto r=plan.rayRequirements();
    DeviceBootstrap boot;
    boot.rayTracing=!off&&r.trace;
    Device d;
    d.init(boot,verify,UINT32_MAX,14,!off&&r.query);
    const auto queue=d.graphQueue();
    const auto supported=(!r.trace||queue.rayTracingPipeline)&&(!r.query||queue.rayQuery);
    if(verify){
        PipelineCache cache(d);
        if(!supported){
            bool rejected{};
            try{Executor test(cache,plan,2);}catch(const std::exception&){rejected=true;}
            ensure(rejected,"Disabled ray path accepted");
            plan=Plan::load(path(argv[1]).parent_path()/"MaskRaster.ir.json");
        }
        Subject(d,cache,std::move(plan)).check(d);
    }else if(supported){
        ensure(argc==4&&(mode=="--time"||mode=="--ticks"),"Expected timing mode and frame count");
        measure<Subject>(d,std::move(plan),uint32_t(std::stoul(argv[3])),load,mode=="--ticks");
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Mask validation diagnostics");
    return supported||off?0:77;
}catch(const std::exception& e){std::cerr<<"Coverage: "<<e.what()<<'\n';return 1;}
