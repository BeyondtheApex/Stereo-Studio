#include "renderer/Plan.hpp"
#include "Pixels.hpp"
#include "gpu/Device.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>

namespace {
using namespace studio;
using namespace studio::render;
using std::filesystem::path;
using namespace studio::render::test;
constexpr int width=80,height=48;
struct Pixel {
    int x,y,eye;
    size_t index()const{return (eye*height+y)*width+x;}
    void near(const char* label,float received,float expected,float tolerance=.001f)const{
        if(!(std::abs(received-expected)<=tolerance)){
            std::fprintf(stderr,"%s eye %d pixel %d %d expected %.8g, got %.8g\n",label,eye,x,y,expected,received);
            throw std::runtime_error("Image mismatch");
        }
    }
    float get(Bytes data,int n)const{return channel(data,index(),n);}
    void rgb(const char* label,Bytes data,float r,float g,float b)const{
        near(label,get(data,0),r);near(label,get(data,1),g);near(label,get(data,2),b);
    }
};
struct Rect {int id,x,y,w;float z;};
// Final covered regions, independent of draw order. The cutout has only its
// right half visible. Neither transparent layer enters depth, shadow or IDs.
constexpr Rect rectangles[]={
    {11,4,4,12,.5f},{12,20,4,12,.5f},{13,36,4,12,.5f},{14,52,4,12,.5f},
    {15,12,18,8,.25f},{16,24,18,16,.75f},{19,44,18,12,.5f},
    {20,4,32,32,.75f},{21,0,32,8,.25f},{22,40,32,24,.5f},{23,61,18,8,.25f}
};
Rect visible(int x,int y,bool shadow=false){
    Rect result{0,0,0,0,1.f};
    for(auto r:rectangles){
        int start=r.x-(shadow?int(16*r.z):0);
        if(y>=r.y&&y<r.y+10&&x>=start&&x<start+r.w&&r.z<result.z)result=r;
    }
    return result;
}
void validateMixed(const Plan& plan,Executor& executor,Receipt receipt){
    auto image=[&](const char* name,size_t bytes=8,size_t layers=2){
        auto data=executor.read(receipt,plan.output(name)).value();
        ensure(data.size()==width*height*bytes*layers,"Readback extent or layer count mismatch");
        return data;
    };
    auto color=image("color"),normal=image("normal"),material=image("material"),motion=image("motion");
    auto ids=image("id",4),depth=image("depth",4),shadow=image("shadow",4,1);
    auto outline=image("outline"),temporal=image("temporal");
    for(int eye=0;eye<2;++eye)for(int y=0;y<height;++y)for(int x=0;x<width;++x){
        const Pixel p{x,y,eye};
        if(!eye)p.near("light depth",at<float>(shadow,p.index()),visible(x,y,true).z,0);
        const int sx=x-2*eye;
        const Rect r=visible(sx,y);
        p.near("id",float(at<uint32_t>(ids,p.index())),float(r.id),0);
        p.near("depth",at<float>(depth,p.index()),r.z,0);
        p.near("coverage",p.get(color,3),1);
        const int displacement=r.id==11?2:r.id==23?1:0;
        p.near("motion.x",p.get(motion,0),float(displacement)/width,.00005f);
        p.near("motion.y",p.get(motion,1),0,.00005f);
        p.near("motion validity",p.get(motion,3),r.id?1.f:0.f);
        p.near("normal validity",p.get(normal,3),r.id?1.f:0.f);
        if(r.id==19)p.rgb("linear normal",normal,.4458f,.00351f,-.8951f);
        else p.rgb("surface normal",normal,0,0,r.id?-1.f:0.f);
        const float roughness=r.id==12||r.id==20?.68f:r.id?.98f:0.f;
        p.rgb("roughness, metallic, AO",material,roughness,0,r.id?1.f:0.f);
        switch(r.id){
            case 0:p.rgb("background",color,0,0,0);break;
            case 11:case 21:p.rgb("red",color,.875f,.125f,.125f);break;
            case 12:case 20:ensure(p.get(color,1)>p.get(color,0),"PBR green");break;
            case 13:ensure(p.get(color,2)>.70f&&p.get(color,0)<.02f,"Custom response");break;
            case 14:p.rgb("instance tint",color,.4375f,.125f,.125f);break;
            case 15:p.rgb("cutout",color,1,1,0);break;
            case 16:p.rgb("ordered blend",color,.21875f,.28125f,.53125f);break;
            case 19:p.rgb("sRGB base plus emission",color,.24711f,.21586f,.21586f);break;
            case 22:
                if(sx<52)p.rgb("first material slot",color,.875f,.125f,.125f);
                else ensure(p.get(color,2)>.70f&&p.get(color,0)<.02f,"Slot override");
                break;
            case 23:p.rgb("vertex displacement",color,.25f,.5f,.75f);break;
        }
        for(int n=0;n<3;n++){
            const float now=p.get(color,n),history=!n&&(x-displacement)%4>=2?1.f:0.f;
            p.near("motion reproject",p.get(temporal,n),r.id?.75f*now+.25f*history:now);
        }
    }
    for(int eye=0;eye<2;++eye){
        const int dx=2*eye;
        Pixel{4+dx,7,eye}.rgb("outline",outline,.21875f,.03125f,.03125f);
        Pixel{9+dx,7,eye}.rgb("interior",outline,.875f,.125f,.125f);
        const auto shade=Pixel{13+dx,36,eye}.get(color,1),lit=Pixel{22+dx,36,eye}.get(color,1);
        ensure(shade>0&&lit>shade+.1f,"Directional shadow or ambient illumination");
    }
}
void waitFor(Device& device,Executor& executor,Receipt receipt){
    STUDIO_VK(device.wait(receipt.point,10'000'000'000ull));
    ensure(executor.ready(receipt),"Submission did not retire");
}
void mixed(Device& device,const path& folder){
    auto plan=Plan::load(folder/"Mixed.ir.json");
    ensure(plan.workCount()==27,"Unexpected material draw count");
    PipelineCache cache(device);
    Executor executor(cache,plan,2);
    Costs first{};
    for(int round=0;round<2;++round){
        auto a=executor.execute(0).value(),b=executor.execute(1).value();
        for(auto receipt:{a,b}){
            waitFor(device,executor,receipt);
            validateMixed(plan,executor,receipt);
        }
        if(!round)first=executor.costs();
    }
    auto c=executor.costs();
    std::printf("Mixed submissions=%llu draws=%llu builds=%llu hits=%llu descriptors=%llu uploaded=%llu read=%llu\n",
        c.submissions,c.draws,c.pipelineBuilds,c.pipelineHits,c.descriptorWrites,
        c.resources.uploadBytes,c.resources.readbackBytes);
    ensure(c.draws==108&&c.submissions==4&&c.pipelineBuilds==11&&c.pipelineHits==16,"Pipeline reuse or draw count");
    ensure(c.descriptorWrites==first.descriptorWrites&&c.resources.uploadBytes==first.resources.uploadBytes,
        "Static material resources were rewritten");
    Executor replacement(cache,plan,1);
    auto receipt=replacement.execute(0).value();
    waitFor(device,replacement,receipt);
    validateMixed(plan,replacement,receipt);
    ensure(!replacement.costs().pipelineBuilds&&replacement.costs().pipelineHits==27,"Rebuilt a static pipeline");
}
void deferred(Device& device,const path& folder){
    const auto plan=Plan::load(folder/"Deferred.ir.json");
    ensure(plan.workCount()==12,"Unexpected supplemental draws");
    Executor exec(device,plan,1);
    Costs warm{};
    for(int round=0;round<2;++round){
        auto receipt=exec.execute(0).value();
        waitFor(device,exec,receipt);
        auto compare=[&](const char* direct,const char* result,size_t bytes){
            auto a=exec.read(receipt,plan.output(direct)).value();
            auto b=exec.read(receipt,plan.output(result)).value();
            ensure(a.size()==width*height*2*bytes&&b.size()==a.size()&&
                   !std::memcmp(a.data(),b.data(),a.size()),result);
            return b;
        };
        auto axes=exec.read(receipt,plan.output("directions")).value();
        constexpr float expected[][3]={{.5f,1,.25f},{0,1,0},{1,0,0},{.5f,0,.5f},{1,1,1},{1,1,0}};
        ensure(axes.size()==2*6*8,"Panorama view size");
        for(int i=0;i<12;++i){
            const auto& c=expected[i<6?i:11-i];
            Pixel{i,0,0}.rgb("panorama",axes,c[0],c[1],c[2]);
        }
        auto color=compare("directColor","color",8),depth=compare("directDepth","depth",4);
        auto normal=compare("directNormal","normal",8),motion=compare("directMotion","motion",8);
        for(int eye=0;eye<2;++eye)for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            Pixel p{x,y,eye};
            const int sx=x-2*eye;
            auto in=[&](int left,int top,int w,int h){
                return sx>=left&&sx<left+w&&y>=top&&y<top+h;
            };
            float r=0,g=0,b=0,z=1,dx=0;
            if(in(4,4,36,20)){r=.75f;g=.25f;b=.25f;z=.5f;dx=2;}
            if(in(24,4,36,16)&&z>.75f){r=.5f;z=.75f;}
            // Two-pixel displacement, with a cutout on the left half.
            if(in(18,6,8,10)){r=0;g=.125f;b=.5f;z=.25f;dx=2;}
            if(in(0,8,12,8)&&z>=.875f)b=.5f;
            if(in(26,8,28,10)){r*=.5f;g=.5f+.5f*g;b*=.5f;}
            p.rgb("deferred with forward overlay",color,r,g,b);
            p.near("continued depth",at<float>(depth,p.index()),z,0);
            p.rgb("continued normal",normal,0,0,z<1?-1.f:0.f);
            p.near("continued velocity",p.get(motion,0),dx/width,.00005f);
            p.near("continued motion validity",p.get(motion,3),z<1?1.f:0.f);
        }
        if(!round)warm=exec.costs();
    }
    auto costs=exec.costs();
    ensure(costs.draws==24&&costs.submissions==2&&costs.dispatches==0&&costs.copies==0&&
        costs.pipelineBuilds==warm.pipelineBuilds&&costs.descriptorWrites==warm.descriptorWrites&&
        costs.resources.uploadBytes==warm.resources.uploadBytes,"Unexpected deferred recording work");
    std::printf("Panorama axes and direct vs deferred stereo color, depth, normals and motion matched. Draws=%llu builds=%llu\n",
        costs.draws,costs.pipelineBuilds);
}
void live(Device& device,const path& folder){
    auto display=Plan::load(folder/"Live.ir.json");
    auto old=Plan::load(folder/"ProducerA.ir.json"),next=Plan::load(folder/"ProducerB.ir.json");
    PipelineCache cache(device);
    Executor a(cache,old,1),b(cache,next,1),consumer(cache,display,2);
    const auto first=a.execute(0).value();
    const std::array base{a.publish(first,old.output("table"),next.input("previous"))};
    const auto second=b.execute(0,base).value();
    auto publish=[&](const Plan& plan,Executor& e,Receipt receipt){
        return std::array{e.publish(receipt,plan.output("paint"),display.input("paint")),
                          e.publish(receipt,plan.output("table"),display.input("display.materials"))};
    };
    auto before=publish(old,a,first),after=publish(next,b,second);
    auto check=[&](Receipt receipt,bool changed){
        waitFor(device,consumer,receipt);
        auto read=[&](const char* name){return consumer.read(receipt,display.output(name)).value();};
        auto color=read("color"),ids=read("id"),comparison=read("comparison");
        for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            Pixel p{x,y,0};
            const bool band=y>=6&&y<16,left=band&&x>=7&&x<19,right=band&&x>=27&&x<39;
            p.near("compute geometry id",float(at<uint32_t>(ids,p.index())),left?3.f:right?4.f:0.f,0);
            if(left){
                if(changed)p.rgb("edited material",color,64.f/255.f,1,16.f/255.f);
                else p.rgb("original material",color,.25f,64.f/255.f,1);
                ensure(p.get(comparison,1)>p.get(comparison,0),"Color-only lighting response");
            }else if(right){
                ensure(p.get(color,1)>p.get(color,0)&&p.get(color,1)>.2f,"Preserved parameter record");
                p.rgb("custom color-only",comparison,0,0,.75f);
            }else{
                p.rgb("background",color,0,0,0);p.rgb("comparison background",comparison,0,0,0);
            }
        }
    };
    auto original=consumer.execute(0,before).value();
    auto edited=consumer.execute(1,after).value();
    // Check the new version first, then a reader of the old one.
    check(edited,true);check(original,false);
    auto frozen=consumer.costs();
    check(consumer.execute(0,after).value(),true);
    check(consumer.execute(1,before).value(),false);
    auto c=consumer.costs();
    std::printf("Live builds=%llu draws=%llu dispatches=%llu editedBytes=%llu rebound=%llu\n",
        c.pipelineBuilds,c.draws,c.dispatches,b.costs().resources.uploadBytes,c.descriptorWrites-frozen.descriptorWrites);
    ensure(c.pipelineBuilds==5&&c.dispatches==4&&c.draws==16&&cache.size()==5,"Recompiled material edits");
    ensure(a.costs().resources.uploadBytes==132&&b.costs().resources.uploadBytes==68,"Unexpected update range");
    ensure(c.resources.uploadBytes==frozen.resources.uploadBytes&&c.descriptorWrites==frozen.descriptorWrites+6,
        "Changed a static resource while rebinding published materials");
}
}
int main(int argc,char** argv)try{
    ensure(argc==2,"Expected standard renderer program directory");
    Device device;
    device.init({},true,UINT32_MAX,14);
    mixed(device,argv[1]);
    live(device,argv[1]);
    deferred(device,argv[1]);
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Standard renderer validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Standard renderer. %s\n",e.what());return 1;
}
