#include "gpu/Device.hpp"
#include "renderer/Plan.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {
using namespace studio;
using namespace studio::render;
using Bytes=std::span<const std::byte>;
template<class T> T at(Bytes data,size_t i){
    ensure(i<data.size()/sizeof(T),"Readback range");
    T value;std::memcpy(&value,data.data()+i*sizeof(T),sizeof(T));return value;
}
struct Group {uint32_t first,count;bool indexed;};
constexpr Group groups[]={{0,133,true},{133,65,false},{198,1,true},{199,1,true},{200,2,true}};
constexpr int width=80,height=48;
struct Shape {int x,y,w,h;};
Shape position(uint32_t batch,int i){
    if(batch==0){
        int x=-128;
        switch(i){case 0:x=-6;break;case 1:x=76;break;case 63:x=12;break;
            case 64:x=24;break;case 128:x=36;break;case 129:x=48;break;}
        return {x,4,4,4};
    }
    if(batch==1)return {2+i%13*5,12+i/13*6,4,4};
    if(batch<4)return {40,42,16,4};
    return {20,42,8,4};
}
// Derive visibility from independent image-space extents. The spherical
// support in this fixture never straddles an additional object boundary.
uint32_t mask(uint32_t batch,uint32_t item,bool shadow){
    auto p=position(batch,int(item));
    auto inside=[&](int shift){
        const double radius=batch==1?2.84:p.w*.5;
        const double center=p.x+p.w*.5+shift;
        return center+radius>=0&&center-radius<=width;
    };
    if(shadow)return inside(-20);
    return uint32_t(inside(0))|(uint32_t(inside(8))<<1);
}
struct Check {
    const Plan& plan;
    Executor& executor;
    Receipt receipt;
    Bytes read(const std::string& name){
        return executor.read(receipt,plan.output(name)).value();
    }
    void list(std::string name,uint32_t batch,bool shadow=false,uint32_t active=UINT32_MAX,
              uint32_t capacity=0,uint32_t error=0){
        Group g=groups[batch];
        if(active==UINT32_MAX)active=g.count;
        if(!capacity)capacity=g.count;
        auto status=read(name+".status"),visible=read(name+".visible"),command=read(name+".command"),
             masks=read(name+".masks");
        ensure(status.size()==4&&at<uint32_t>(status,0)==error,"Visibility error status");
        ensure(visible.size()==capacity*8&&masks.size()==std::max(1u,active)*4,"Visibility buffer size");
        ensure(command.size()==(g.indexed?20:16),"Visibility draw command size");
        std::vector<uint32_t> expected;
        for(uint32_t i=0;i<std::max(1u,active);i++){
            auto m=i<active&&!(error&6)?mask(batch,i,shadow):0u;
            if(at<uint32_t>(masks,i)!=m){
                std::fprintf(stderr,"%s item %u expected eye mask %u received %u\n",name.c_str(),i,m,at<uint32_t>(masks,i));
                throw std::runtime_error("Eye mask mismatch");
            }
            if(!error&&m){expected.push_back(g.first+i);expected.push_back(m);}
        }
        ensure(expected.size()<=2*capacity,"Reference visibility overflow");
        const uint32_t words[]={6,uint32_t(expected.size()/2),batch==1||batch==3?6u:0u,batch==3?4u:0u,0};
        ensure(std::memcmp(command.data(),words,command.size())==0,"Indirect first, offset or count");
        expected.resize(capacity*2);
        ensure(std::memcmp(visible.data(),expected.data(),visible.size())==0,"Stable source order or zero tail");
    }
    void images(){
        for(auto label:{"color","depth","id","shadow"}){
            const auto a=read(std::string("reference.")+label),b=read(std::string("selected.")+label),
                       c=read(std::string("mixed.")+label);
            if(a.size()!=b.size()||std::memcmp(a.data(),b.data(),a.size())||
               a.size()!=c.size()||std::memcmp(a.data(),c.data(),a.size())){
                std::fprintf(stderr,"Uncompressed and selected %s differ\n",label);
                throw std::runtime_error("GPU selection changed pixels");
            }
        }
        auto ids=read("selected.id"),overflow=read("overflow.id"),zero=read("zero.color"),color=read("selected.color");
        ensure(ids.size()==width*height*2*4&&zero.size()==ids.size()*2,"Stereo output size");
        for(int eye=0;eye<2;++eye)for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            const auto i=(eye*height+y)*width+x;
            const int sx=x-eye*8;
            uint32_t object=0;
            for(uint32_t b=0;b<3;++b)for(uint32_t row=0;row<groups[b].count;++row){
                auto p=position(b,int(row));
                if(sx>=p.x&&sx<p.x+p.w&&y>=p.y&&y<p.y+p.h)
                    object=b==0?100+row:b==1?300+row:500;
            }
            ensure(at<uint32_t>(ids,i)==object,"Unexpected projected source ID");
            ensure(at<uint32_t>(overflow,i)==(object<300?0:object),"Overflow was not isolated to the rejected batch");
            ensure(at<uint64_t>(zero,i)==0x3c00000000000000ull,"An empty selection drew pixels");
            if(sx>=20&&sx<28&&y>=42&&y<46)
                ensure(at<uint64_t>(color,i)==0x3c00380034000000ull,"Transparent ordering changed");
        }
    }
    void run(){
        for(uint32_t i=0;i<9;++i)list("lists."+std::to_string(i),i<4?i:i-4,i<4);
        for(uint32_t i=0;i<5;++i)list("local."+std::to_string(i),i==4?4:i%2,i<2);
        list("zero.0",0,false,0);
        list("overflow.0",0,false,133,5,1);
        list("badPlane.0",0,false,133,133,4);
        list("badBound.0",0,false,1,1,2);
        images();
    }
};
void verify(Device& device,const std::filesystem::path& file){
    auto plan=Plan::load(file);
    Executor executor(device,plan,2);
    for(unsigned round=0;round<2;++round){
        auto a=executor.execute(0).value(),b=executor.execute(1).value();
        for(auto r:{a,b}){
            STUDIO_VK(device.wait(r.point,10'000'000'000ull));
            ensure(executor.ready(r),"Indirect visibility receipt did not retire");
            Check{plan,executor,r}.run();
        }
    }
    auto c=executor.costs();
    std::printf("Visibility steps=%u draws=%llu dispatches=%llu guards=%llu copies=%llu builds=%llu hits=%llu\n",
        plan.workCount(),c.draws,c.dispatches,c.guardDispatches,c.copies,c.pipelineBuilds,c.pipelineHits);
    // Only IDs are requested for the overflow case. Its final transparent
    // color draw and its selection kernel must be culled together.
    ensure(plan.workCount()==99&&c.draws==4*56&&c.dispatches==4*43&&c.guardDispatches==4*64&&!c.copies,
        "Unexpected indirect visibility workload");
}
}
int main(int argc,char** argv)try{
    ensure(argc==2,"Expected visibility plan");
    Device device;
    device.init({},true,UINT32_MAX,14);
    verify(device,argv[1]);
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Visibility validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Visibility. %s\n",e.what());return 1;
}
