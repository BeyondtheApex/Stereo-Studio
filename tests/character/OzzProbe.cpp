// Isolated microbenchmark for studio.glb and companion.glb. Compares the
// original samples, ozz's complete runtime, and ozz sampling + native SLERP.
// This executable approximates near-static STEP channels as linear solely to
// isolate the vendor pipeline. The production importer preserves STEP exactly.
#include "character/Internal.hpp"
#include <ozz/animation/offline/raw_skeleton.h>
#include <ozz/animation/offline/skeleton_builder.h>
#include <ozz/animation/offline/raw_animation.h>
#include <ozz/animation/offline/animation_builder.h>
#include <ozz/animation/offline/animation_optimizer.h>
#include <ozz/animation/runtime/animation.h>
#include <ozz/animation/runtime/skeleton.h>
#include <ozz/animation/runtime/sampling_job.h>
#include <ozz/animation/runtime/blending_job.h>
#include <ozz/animation/runtime/local_to_model_job.h>
#include <ozz/base/maths/soa_transform.h>
#include <ozz/base/maths/simd_math.h>
#include <ozz/base/memory/allocator.h>
#include <array>
#include <chrono>
#include <iostream>
#include <memory>

namespace o=ozz::animation;
namespace m=ozz::math;
namespace f=ozz::animation::offline;
namespace s=studio::rig;
constexpr int maxJ=128;
using Clock=std::chrono::steady_clock;

m::Float3 v3(glm::vec3 v){return {v.x,v.y,v.z};}
m::Quaternion q4(glm::quat q){return {q.x,q.y,q.z,q.w};}
m::Transform bind(const s::Node& n) {
    return {v3(n.rest.pos),q4(n.rest.rot),v3(n.rest.scale)};
}
struct Prepared {
    ozz::unique_ptr<o::Skeleton> skeleton;
    ozz::unique_ptr<o::Animation> source[2],optimized[2];
};
Prepared convert(const s::MotionSet& in) {
    Prepared out;
    const int n=int(in.order.size());
    s::check(n<=maxJ&&in.clips.size()>=2,"benchmark needs two clips and no more than 128 nodes");
    std::vector<int> lookup(n);
    for(int i=0;i<n;++i)lookup[in.order[i]]=i;
    f::RawSkeleton raw;
    const auto fill=[&](auto&& self,int parent,f::RawSkeleton::Joint::Children& list)->void {
        for(int node:in.order)if(in.nodes[node].parent==parent) {
            auto& x=in.nodes[node];
            list.emplace_back();
            auto& joint=list.back();
            joint.name=x.name.c_str();
            joint.transform=bind(x);
            self(self,node,joint.children);
        }
    };
    fill(fill,-1,raw.roots);
    out.skeleton=f::SkeletonBuilder{}(raw);
    s::check(bool(out.skeleton),"ozz skeleton build failed");
    for(int a=0;a<2;++a) {
        auto start=Clock::now();
        auto& seq=in.motions[a];
        f::RawAnimation clip;
        clip.name=in.clips[a].name.c_str();
        clip.duration=in.clips[a].duration;
        clip.tracks.resize(n);
        size_t bytes=0,payload=0,sourceKeys=0;
        for(auto& channel:seq.tracks) {
            auto& track=clip.tracks[lookup[channel.node]];
            bytes+=sizeof(s::Track)+channel.values.capacity()*sizeof(glm::vec4)+channel.time.capacity()*sizeof(float);
            payload+=channel.time.size()*(channel.kind==s::Property::Rotation?20:16);
            sourceKeys+=channel.time.size();
            s::check(channel.curve!=s::Curve::Hermite,"benchmark supports linear source clips only");
            if(channel.curve==s::Curve::Step)for(auto v:channel.values)
                s::check(glm::distance(v,channel.values.front())<.001f,"benchmark needs near-static STEP channels");
            for(size_t i=0;i<channel.time.size();++i) {
                auto t=channel.time[i]-seq.start;
                auto v=channel.values[i];
                if(channel.kind==s::Property::Position)
                    track.translations.push_back({t,v3(glm::vec3(v))});
                if(channel.kind==s::Property::Rotation)
                    track.rotations.push_back({t,m::Quaternion(v.x,v.y,v.z,v.w)});
                if(channel.kind==s::Property::Scale)
                    track.scales.push_back({t,v3(glm::vec3(v))});
            }
        }
        for(int i=0;i<n;++i) {
            auto& track=clip.tracks[i];
            auto t=bind(in.nodes[in.order[i]]);
            if(track.translations.empty())track.translations.push_back({0,t.translation});
            if(track.rotations.empty())track.rotations.push_back({0,t.rotation});
            if(track.scales.empty())track.scales.push_back({0,t.scale});
        }
        s::check(clip.Validate(),"invalid ozz raw clip");
        out.source[a]=f::AnimationBuilder{}(clip);
        f::RawAnimation reduced;
        f::AnimationOptimizer optimizer;optimizer.setting.tolerance=.001f;
        s::check(optimizer(clip,*out.skeleton,&reduced),"ozz optimizer failed");
        out.optimized[a]=f::AnimationBuilder{}(reduced);
        size_t keys=0;
        for(auto& t:reduced.tracks)keys+=t.translations.size()+t.rotations.size()+t.scales.size();
        std::cout<<in.clips[a].name<<" keys="<<sourceKeys<<" gltf_channel_bytes="<<payload
                 <<" native_tracks_bytes="<<bytes<<" ozz_raw="<<clip.size()<<" ozz_clip="<<out.source[a]->size()
                 <<" ozz_optimized="<<out.optimized[a]->size()<<" reduced_keys="<<keys<<" prepare_ms="
                 <<std::chrono::duration<double,std::milli>(Clock::now()-start).count()<<"\n";
    }
    return out;
}
struct Direct {
    s::Transform l[2][maxJ];
    glm::mat4 model[maxJ];
    void sample(const s::MotionSet& data,int a,float blend,int id=0){
        auto& clip=data.motions[a];
        float t=blend*data.clips[a].duration+clip.start;
        for(int i:data.order)l[id][i]=data.nodes[i].rest;
        for(const auto& track:clip.tracks) {
            auto& tr=l[id][track.node];glm::vec4 v=track.sample(t);
            switch(track.kind) {
            case s::Property::Position: tr.pos=glm::vec3(v);break;
            case s::Property::Scale: tr.scale=glm::vec3(v);break;
            case s::Property::Rotation: tr.rot=glm::normalize(glm::quat(v.w,v.x,v.y,v.z));break;
            default:break;
            }
        }
    }
    void evaluate(const s::MotionSet& data,float blend) {
        for(int i:data.order) {
            auto& tr=l[0][i];const auto& b=l[1][i];
            if(blend>0) {
                tr.pos=glm::mix(tr.pos,b.pos,blend);
                tr.scale=glm::mix(tr.scale,b.scale,blend);
                tr.rot=glm::normalize(glm::slerp(tr.rot,b.rot,blend));
            }
            int p=data.nodes[i].parent;
            model[i]=p<0?tr.matrix():model[p]*tr.matrix();
        }
    }
};
struct Ozz {
    o::SamplingJob::Context first,second;
    m::SoaTransform pose[3][maxJ/4];
    m::Float4x4 model[maxJ];
    Ozz(int n):first(n),second(n){}
    void sample(const o::Animation& clip,float t,int id=0) {
        o::SamplingJob job;job.context=id?&second:&first;
        job.animation=&clip;job.ratio=t;
        job.output={pose[id],size_t(clip.num_soa_tracks())};
        s::check(job.Run(),"sampling failed");
    }
    void evaluate(const o::Skeleton& skeleton,float blend) {
        const auto count=size_t(skeleton.num_soa_joints());
        if(blend>0) {
            o::BlendingJob::Layer layers[2];
            for(int i=0;i<2;++i){
                layers[i].weight=i?blend:1-blend;
                layers[i].transform={pose[i],count};
            }
            o::BlendingJob mixer;
            mixer.rest_pose=skeleton.joint_rest_poses();
            mixer.layers=ozz::make_span(layers);mixer.output={pose[2],count};
            s::check(mixer.Run(),"blend failed");
        }
        o::LocalToModelJob fk;
        fk.skeleton=&skeleton;
        fk.input={pose[blend>0?2:0],count};fk.output=ozz::make_span(model);
        s::check(fk.Run(),"fk failed");
    }
    void unpack(const s::MotionSet& raw,Direct& d,int id) {
        for(size_t base=0;base<raw.order.size();base+=4) {
            auto& lane=pose[id][base/4];float buf[3][4][4];
            m::StorePtrU(lane.translation.x,buf[0][0]);
            m::StorePtrU(lane.translation.y,buf[0][1]);
            m::StorePtrU(lane.translation.z,buf[0][2]);
            m::StorePtrU(lane.rotation.x,buf[1][0]);
            m::StorePtrU(lane.rotation.y,buf[1][1]);
            m::StorePtrU(lane.rotation.z,buf[1][2]);
            m::StorePtrU(lane.rotation.w,buf[1][3]);
            m::StorePtrU(lane.scale.x,buf[2][0]);
            m::StorePtrU(lane.scale.y,buf[2][1]);
            m::StorePtrU(lane.scale.z,buf[2][2]);
            for(size_t j=0;j<4&&base+j<raw.order.size();++j) {
                auto& t=d.l[id][raw.order[base+j]];
                t.pos={buf[0][0][j],buf[0][1][j],buf[0][2][j]};
                t.rot=glm::normalize(glm::quat(buf[1][3][j],buf[1][0][j],buf[1][1][j],buf[1][2][j]));
                t.scale={buf[2][0][j],buf[2][1][j],buf[2][2][j]};
            }
        }
    }
    glm::vec3 point(int index) {
        glm::vec3 p;
        m::Store3PtrU(model[index].cols[3],&p.x);
        return p;
    }
};
struct Meter:ozz::memory::Allocator {
    ozz::memory::Allocator* prev=ozz::memory::default_allocator();
    size_t bytes=0;
    void* Allocate(size_t n,size_t alignment) override {bytes+=n;return prev->Allocate(n,alignment);}
    void Deallocate(void* ptr) override {prev->Deallocate(ptr);}
};
void verify(const s::MotionSet& raw,const Prepared& prepared,bool optimize) {
    const auto& clips=optimize?prepared.optimized:prepared.source;
    Direct d,hybrid;
    Ozz z(int(raw.order.size()));
    for(int mode=0;mode<3;++mode) {
        double hWorst=0,hSquared=0,worst=0,squared=0;size_t count=0;int joint=0;
        for(int i=0;i<=240;++i) {
            const float t=i/240.f;
            int clip=mode==1;
            d.sample(raw,clip,t);z.sample(*clips[clip],t);
            if(mode==2){d.sample(raw,1,t,1);z.sample(*clips[1],t,1);}
            float blend=mode==2?.35f:0.f;
            z.unpack(raw,hybrid,0);
            if(blend>0)z.unpack(raw,hybrid,1);
            hybrid.evaluate(raw,blend);
            d.evaluate(raw,blend);z.evaluate(*prepared.skeleton,blend);
            for(int k=0;k<int(raw.order.size());++k) {
                int node=raw.order[k];
                double mm=1000*glm::distance(glm::vec3(d.model[node][3]),z.point(k));
                double h=1000*glm::distance(glm::vec3(d.model[node][3]),glm::vec3(hybrid.model[node][3]));
                hWorst=std::max(hWorst,h);hSquared+=h*h;
                if(mm>worst){worst=mm;joint=node;}
                squared+=mm*mm;++count;
            }
        }
        std::cout<<(optimize?"optimized":"built")<<" mode="<<mode<<" max_mm="<<worst
                 <<" rms_mm="<<std::sqrt(squared/count)<<" at="<<raw.nodes[joint].name<<" hybrid_max_mm="<<hWorst<<" hybrid_rms_mm="<<std::sqrt(hSquared/count)<<"\n";
    }
}
template<class Run>
void test(int actors,const char* impl,Run run) {
    std::vector<double> times;double sum=0;
    for(int frame=-90;frame<960;++frame) {
        auto now=Clock::now();
        for(int i=0;i<actors;++i){
            float a=((frame+1024+i*41)%173)/173.f,b=((frame+1024+i*31)%157)/157.f;
            sum+=run(i,a,b);
        }
        double elapsed=std::chrono::duration<double,std::nano>(Clock::now()-now).count();
        if(frame>=0)times.push_back(elapsed/actors);
    }
    std::sort(times.begin(),times.end());
    std::cout<<"actors="<<actors<<" method="<<impl<<" ns/actor p50="<<times[times.size()/2]
             <<" p95="<<times[times.size()*95/100]<<" p99="<<times[times.size()*99/100]
             <<" token="<<sum<<"\n";
}
int main(int argc,char** argv){
    if(argc<2){std::cerr<<"usage: studio_ozz_probe assets/characters/studio.glb assets/characters/companion.glb\n";return 1;}
    for(int file=1;file<argc;++file) {
        auto start=Clock::now();
        auto data=s::importMotionSet(argv[file]);
        std::cout<<argv[file]<<" joints="<<data->nodes.size()<<" load_ms="
                 <<std::chrono::duration<double,std::milli>(Clock::now()-start).count()<<"\n";
        auto p=convert(*data);
        const int n=int(data->order.size());
        Meter meter;
        ozz::memory::SetDefaulAllocator(&meter);
        {o::SamplingJob::Context ctx(n);}
        ozz::memory::SetDefaulAllocator(meter.prev);
        std::cout<<"per clip context heap="<<meter.bytes<<" header="<<sizeof(o::SamplingJob::Context)<<"\n";
        verify(*data,p,false);verify(*data,p,true);
        for(int count:{1,16,64}) {
            std::vector<Direct> native(count);
            std::vector<std::unique_ptr<Ozz>> ozzActors;
            for(int i=0;i<count;++i)ozzActors.push_back(std::make_unique<Ozz>(n));
            test(count,"native",[&](int id,float a,float b){
                auto& d=native[id];
                d.sample(*data,0,a);d.sample(*data,1,b,1);d.evaluate(*data,.35f);
                return d.model[data->order.back()][3][2];
            });
            for(bool opt:{false,true}) {
                auto& clips=opt?p.optimized:p.source;
                test(count,opt?"ozz-reduced":"ozz",[&](int id,float a,float b){
                    auto& z=*ozzActors[id];
                    z.sample(*clips[0],a);z.sample(*clips[1],b,1);z.evaluate(*p.skeleton,.35f);
                    return z.point(n-1).z;
                });
                test(count,opt?"hybrid-reduced":"hybrid",[&](int id,float a,float b){
                    auto& d=native[id];auto& z=*ozzActors[id];
                    z.sample(*clips[0],a);z.sample(*clips[1],b,1);
                    z.unpack(*data,d,0);z.unpack(*data,d,1);d.evaluate(*data,.35f);
                    return d.model[data->order.back()][3][2];
                });
            }
        }
    }
}
