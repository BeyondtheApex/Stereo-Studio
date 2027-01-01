#include "renderer/Session.hpp"
#include "renderer/Table.hpp"
#include "standard/Acceleration.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>

namespace {
using namespace studio;
using namespace studio::render;
constexpr int width=32,height=16;
using Color=std::array<float,4>;
using ImageData=std::array<Color,width*height>;
using Guides=std::array<ImageData,3>;
constexpr Color left{.5f,.25f,.125f,1.f},right{.5f,.125f,.5f,1.f};
constexpr Color emission{.03125f,0,0,0};
struct Noise {double raw{},filtered{};uint32_t pixels{};};
Color base(int x,int y,float shift,bool split){
    x+=int(shift*16);
    if(x<8||x>=24||y<4||y>=12)return {};
    return x<16||!split?left:right;
}
void checkColor(const Color& value,const Color& reference,const char* kind){
    for(int i=0;i<4;i++)ensure(std::abs(value[i]-reference[i])<2.e-6f,kind);
}
void check(Session& session,Unit unit,uint32_t count,float shift,Noise& noise,const Guides& raster,bool split){
    const auto& decision=session.decision(unit);
    ensure(decision.state==Delivery::Submitted&&decision.receipt&&session.ready(unit,*decision.receipt),
           "Missing hybrid delivery");
    const auto& plan=session.plan(unit);
    auto history=std::ranges::find(decision.inputs,plan.input("previous"),&Selection::port);
    ensure(history!=decision.inputs.end()&&history->initial==(count==1),"Wrong feedback selection");
    auto read=[&](const char* name){
        auto bytes=session.read(unit,*decision.receipt,plan.output(name)).value();
        ImageData result{};
        ensure(bytes.size()==sizeof(result),"Wrong hybrid image size");
        std::memcpy(result.data(),bytes.data(),bytes.size());
        return result;
    };
    const auto samples=read("samples"),filtered=read("filtered"),composite=read("image");
    const auto guide=read("guide");
    ensure(guide==raster[1+int(4*shift)],"Raster-only and hybrid geometry diverged");
    ImageData mean{};
    for(int y=0;y<height;++y)for(int x=0;x<width;++x){
        const auto index=y*width+x;
        auto& result=mean[index];
        const auto albedo=base(x,y,shift,split);
        if(albedo[3]){
            for(uint32_t i=0;i<count;++i){
                const float cosine=(float((i+x+2*y)%4)+.5f)*.25f;
                for(int k=0;k<3;k++)result[k]+=(emission[k]+cosine*albedo[k])/count;
            }
        }
        result[3]=float(count);
        checkColor(samples[index],result,"Incorrect accumulation, camera, material or sample count");
    }
    for(int y=0;y<height;++y)for(int x=0;x<width;++x){
        const int index=y*width+x;
        const auto albedo=base(x,y,shift,split);
        const bool hit=albedo[3]>0;
        Color expected{},mixed{};
        float sum=0;
        for(int j=std::max(0,y-1);j<=std::min(height-1,y+1);++j)
            for(int i=std::max(0,x-1);i<=std::min(width-1,x+1);++i){
                const auto neighbor=base(i,j,shift,split);
                if((neighbor[3]>0)!=hit)continue;
                float distance=0;
                for(int k=0;k<3;++k){
                    const float difference=neighbor[k]-albedo[k];
                    distance+=difference*difference;
                }
                const auto weight=float((i==x?2:1)*(j==y?2:1))/(1+32*distance);
                sum+=weight;
                for(int k=0;k<3;k++)expected[k]+=mean[j*width+i][k]*weight;
            }
        for(int k=0;k<3;k++){
            expected[k]/=sum;
            mixed[k]=.75f*expected[k]+(hit?.25f*albedo[k]:0.f);
        }
        expected[3]=mixed[3]=hit?1.f:0.f;
        checkColor(filtered[index],expected,"Denoising crossed a silhouette");
        checkColor(composite[index],mixed,"Incorrect raster and ray mixture");
        if(hit&&count==1){
            const double limit=emission[0]+.5*albedo[0];
            noise.raw+=std::pow(samples[index][0]-limit,2);
            noise.filtered+=std::pow(filtered[index][0]-limit,2);
            ++noise.pixels;
        }
        if(hit&&count==4)ensure(std::abs(samples[index][0]-(emission[0]+.5f*albedo[0]))<2.e-6f,
                               "Four samples did not converge");
    }
}
std::array<float,36> camera(float shift){
    std::array<float,36> values{};
    for(int offset:{0,16}){
        for(int k=0;k<4;k++)values[offset+5*k]=1;
        values[offset+3]=-shift;
    }
    values[32]=shift;
    values[35]=1;
    return values;
}
void fallback(Device& d,const std::filesystem::path& folder,Guides& raster,bool split){
    auto plan=Plan::load(folder/(split?"Raster.ir.json":"RasterFlat.ir.json"));
    auto needs=plan.rayRequirements();
    ensure(!needs.query&&!needs.trace&&!needs.indirect&&!d.raySupport,"Raster fallback requested ray capabilities");
    Executor draw(d,plan,1);
    Table cameras(d,plan,"camera",144);
    for(uint32_t i=0;i<raster.size();++i){
        const float shift=(int(i)-1)*.25f;
        const auto view=camera(shift);
        auto input=cameras.write({1,i+1},std::as_bytes(std::span(view))).value();
        auto receipt=draw.execute(0,std::span(&input.records,1)).value();
        STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
        auto bytes=draw.read(receipt,plan.output("image")).value();
        ensure(bytes.size()==sizeof(ImageData),"Wrong raster image size");
        std::memcpy(raster[i].data(),bytes.data(),bytes.size());
        for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            const auto pixel=raster[i][y*width+x];
            checkColor(pixel,base(x,y,shift,split),"Raster-only transform or material mismatch");
        }
    }
    auto costs=draw.costs();
    ensure(costs.draws==raster.size()&&!costs.traces&&!costs.hierarchyBuilds,"Unexpected raster-only work");
    std::cout<<"fallback=3 instances=2 split="<<split<<" pixels="<<raster.size()*width*height<<'\n';
}
void adapters(const Plan& plan){
    const auto& ir=plan.description();
    auto table=std::ranges::find(ir.resources,"surface.instances",&wire::RenderResource::name);
    ensure(table!=ir.resources.end()&&table->initial,"Missing standard instance records");
    auto rows=*table->initial;
    auto instances=standard::rayInstances(rows,[](const standard::Instance& r){return r.object==911?1:2;});
    const auto& build=std::get<wire::RenderBuild>(ir.steps.at(1).value);
    ensure(instances.size()==2&&build.instances.size()==instances.size(),"Wrong triangle scene");
    for(size_t i=0;i<instances.size();++i){
        const auto& a=instances[i];
        const auto& b=build.instances[i];
        ensure(a.instanceCustomIndex==b.id&&a.mask==b.mask&&
               !std::memcmp(&a.transform,b.transform.data(),sizeof(a.transform)),"Native instance mismatch");
    }
    auto reject=[&](auto call){
        try{call();}catch(const std::invalid_argument&){return;}
        throw std::runtime_error("Invalid standard table accepted");
    };
    reject([&]{standard::rayInstances(std::span(rows).subspan(1));});
    for(int mask:{-1,256})reject([&]{standard::rayInstances(rows,[&](const auto&){return mask;});});
    for(auto id:{0u,0x1000000u,911u}){
        auto bad=rows;
        bad[32+29]=id;
        reject([&]{standard::rayInstances(bad);});
    }
    rows[0]=0;
    reject([&]{standard::rayInstances(rows);});
    std::cout<<"native_instances=2 native_rejections=7\n";
}
void run(Device& d,const std::filesystem::path& folder,const Guides& raster,bool split){
    auto plan=Plan::load(folder/"Seed.ir.json");
    Executor seed(d,plan,1);
    auto initial=seed.publish(seed.execute(0).value(),plan.output("zero"),0);
    Session session(d,folder/(split?"Hybrid.ir.json":"HybridFlat.ir.json"));
    const auto preview=session.unit("preview"),exposure=session.unit("exposure");
    adapters(session.plan(preview));
    Table cameras(d,session.plan(preview),"camera",144,4);
    const auto event=session.event("capture");
    Noise noise{};
    for(uint32_t i=0;i<15;++i){
        // Move the live camera while the exposure keeps its original table.
        const float shift=i<3||i>=11?0.f:i<7?.25f:-.25f;
        if(i==3||i==7)session.invalidate(preview);
        const auto view=camera(shift);
        auto input=cameras.write({1,i+1},std::as_bytes(std::span(view))).value();
        const std::array host{HostValue{session.source("empty"),initial},
                              HostValue{session.source("preview/camera"),input.records},
                              HostValue{session.source("exposure/camera"),input.records}};
        const Sample sample{31,i<11?1u:2u,i<11?i+1:i-10,double(i)/60.,0};
        const Signal signal{event,i==0?1u:i==5?2u:3u};
        const auto trigger=i==0||i==5||i==7;
        session.advance({sample,host,std::span(&signal,trigger?1:0),true,!i?199u:200u});
        STUDIO_VK(d.wait(d.submittedPoint(),10'000'000'000ull));
        session.poll();
        const auto count=i<3?i+1:i<7?i-2:i<11?i-6:i-10;
        check(session,preview,count,shift,noise,raster,split);
        const auto& delivery=session.decision(exposure);
        if(!i)ensure(delivery.state==Delivery::Deferred&&!delivery.receipt,"Unbudgeted exposure");
        else if(i<11){
            const auto n=i<5?i:i<7?i-4:i-6;
            ensure(delivery.iteration+1==n&&delivery.last==(n==4)&&
                   delivery.sample.sequence==(i<5?1:i<7?6:8),"Unfrozen exposure");
            check(session,exposure,n,i<5?0.f:shift,noise,raster,split);
            if(i==6)ensure(session.cancel(exposure,2),"Could not cancel an in-flight accumulation");
        }else ensure(delivery.state==Delivery::Idle,"Unrequested exposure");
    }
    const auto a=session.costs(preview),b=session.costs(exposure);
    ensure(a.accepted==15&&b.accepted==10&&b.deferred==1&&b.cancelled==1,"Incorrect session accounting");
    ensure(a.executor.hierarchyBuilds==1&&b.executor.hierarchyBuilds==1&&a.executor.traces==15&&b.executor.traces==10&&
           a.executor.pipelineBuilds+b.executor.pipelineBuilds==5&&a.executor.pipelineHits+b.executor.pipelineHits==5,
           "Unnecessary AS, pipeline or SBT construction");
    ensure(noise.pixels&&noise.filtered<noise.raw*.2,"The spatial filter did not reduce error");
    const auto rms=std::sqrt(noise.filtered/noise.pixels);
    ensure(rms<=(split?.016345:.014264),"Higher residual noise");
    std::cout<<"split="<<split<<" preview=15 exposure=10 sample_cycle=4 cancelled=1 deferred=1 histories=2 builds=2 traces=25"
             <<" first_sample_rms="<<std::sqrt(noise.raw/noise.pixels)
             <<" filtered_rms="<<rms<<'\n';
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==2,"Expected a hybrid program directory");
    std::array<Guides,2> raster{};
    {
        studio::Device device;
        device.init({},true,UINT32_MAX,14);
        for(bool split:{false,true})fallback(device,argv[1],raster[split],split);
        device.destroy();
        studio::ensure(!device.validationErrors&&!device.validationWarnings,"Raster validation diagnostics");
    }
    studio::DeviceBootstrap boot;
    boot.rayTracing=true;
    studio::Device device;
    device.init(boot,true,UINT32_MAX,14);
    const bool available=device.graphQueue().rayTracingPipeline;
    if(available)for(bool split:{false,true})run(device,argv[1],raster[split],split);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Hybrid validation diagnostics");
    return available?0:77;
}catch(const std::exception& e){
    std::cerr<<"Hybrid: "<<e.what()<<'\n';
    return 1;
}
