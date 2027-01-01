#include "character/Character.hpp"
#include "character/HandProbe.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace studio;
using glm::vec3;
void check(bool ok,const char* message){
    if(!ok)throw std::runtime_error(message);
}
struct Point { vec3 p,n; };
struct Quality {
    int reverse{},thumb{},stretched{};
    float maxRatio{};
};
struct Audit {
    bool left;
    std::vector<uint32_t> ids;
    std::vector<glm::uvec3> faces;
    std::vector<int> digit;
    std::vector<Point> rest;
    std::array<float,5> tip{};
    float change{},ball{},box{},bind{},pad{};
    HandProbe oldProbe,newProbe;
    Quality before,after;
    Audit(Character& raw,Character& actor,bool side):left(side){
        actor.update({});
        raw.update({});
        std::vector<int> map(raw.vertices().size(),-1);
        for(auto t:raw.handTriangles(left)){
            for(int k=0;k<3;++k){
                const auto id=t[k];
                if(map[id]<0){
                    map[id]=int(ids.size());
                    ids.push_back(id);
                    digit.push_back(raw.handDigit(id,left));
                }
                t[k]=map[id];
            }
            faces.push_back(t);
        }
        rest=capture(raw);
        for(size_t i=0;i<ids.size();++i)if(digit[i]>=0)
            tip[digit[i]]=std::max(tip[digit[i]],rest[i].p.y);
        check(*std::min_element(tip.begin(),tip.end())>18,"unidentified finger");
        oldProbe.bind(raw,left);
        newProbe.bind(actor,left);
    }
    std::vector<Point> capture(const Character& c)const{
        const auto palm=left?c.leftHand():c.rightHand();
        const auto inv=glm::conjugate(left?c.leftPalmRotation():c.rightPalmRotation());
        std::vector<Point> data;
        data.reserve(ids.size());
        for(auto i:ids){
            auto n=inv*glm::normalize(glm::mat3(c.skinMatrix(i))*vec3(c.vertices()[i].normal));
            data.push_back({1000.f*(inv*(c.surfacePoint(i)-palm)),n});
        }
        return data;
    }
    // Compare winding against transformed vertex normals. Ignore tiny
    // triangles and original winding discrepancies in the scan.
    Quality quality(const std::vector<Point>& now)const{
        Quality q;
        for(auto t:faces){
            const auto a=rest[t.x],b=rest[t.y],c=rest[t.z];
            const auto u=now[t.x],v=now[t.y],w=now[t.z];
            const vec3 A=glm::cross(b.p-a.p,c.p-a.p),B=glm::cross(v.p-u.p,w.p-u.p);
            if(glm::length(A)>.2f&&
               glm::dot(glm::normalize(A),glm::normalize(a.n+b.n+c.n))>.2f&&
               glm::dot(glm::normalize(B),glm::normalize(u.n+v.n+w.n))<-.2f){
                ++q.reverse;
                if(!digit[t.x]||!digit[t.y]||!digit[t.z])++q.thumb;
            }
            for(int i=0;i<3;++i){
                const auto from=t[i],to=t[(i+1)%3];
                if(from>=to)continue;
                const float length=glm::distance(rest[from].p,rest[to].p);
                if(length<=.06f)continue;
                const float ratio=glm::distance(now[from].p,now[to].p)/length;
                q.maxRatio=std::max(q.maxRatio,ratio);
                if(ratio>1.8f)++q.stretched;
            }
        }
        return q;
    }
    void sample(Character& raw,Character& actor,int frame){
        const auto old=capture(raw),now=capture(actor);
        const auto palm=left?actor.leftHand():actor.rightHand();
        const auto hand=left?actor.leftPalmRotation():actor.rightPalmRotation();
        const auto wrist=left?actor.leftWrist():actor.rightWrist();
        check(wrist==(left?raw.leftWrist():raw.rightWrist())&&
              palm==(left?raw.leftHand():raw.rightHand())&&
              hand==(left?raw.leftPalmRotation():raw.rightPalmRotation()),"hand path changed");
        for(float y:{.01f,.031f,.06f}){
            const vec3 center=palm+hand*vec3(0,y,.06f);
            const auto a=newProbe.sphere(actor,center,.042f),b=oldProbe.sphere(raw,center,.042f);
            ball=std::max(ball,1000*std::abs(a.gap-b.gap));
        }
        const vec3 half(.12f,.16f,.007f),center=palm+hand*vec3(0,.04f,.15f);
        auto a=newProbe.box(actor,center,half,hand),b=oldProbe.box(raw,center,half,hand);
        box=std::max(box,1000*std::abs(a.gap-b.gap));
        for(size_t i=0;i<ids.size();++i){
            const float delta=glm::distance(old[i].p,now[i].p);
            check(std::isfinite(delta),"non-finite skin pose");
            if(frame==0)bind=std::max(bind,delta);
            change=std::max(change,delta);
            const int d=digit[i];
            if(d>=0&&rest[i].p.y>tip[d]-18)pad=std::max(pad,delta);
        }
        if(frame==6){
            before=quality(old);
            after=quality(now);
        }
    }
    void report()const{
        std::cout<<"left="<<left<<" reverse="<<before.reverse<<"->"<<after.reverse
                 <<" thumb="<<before.thumb<<"->"<<after.thumb
                 <<" stretched="<<before.stretched<<"->"<<after.stretched
                 <<" ratio="<<before.maxRatio<<"->"<<after.maxRatio<<" max_mm="<<change
                 <<" bind_mm="<<bind<<" tip_mm="<<pad<<" box_mm="<<box<<" ball_mm="<<ball<<'\n';
        check(bind<.002f&&pad<.005f&&box<.02f&&ball<.02f,"contact or rest pose changed");
        check(after.maxRatio<6.5f&&change<16,"stretch exceeds measured envelope");
        check(after.reverse*4<before.reverse*3&&after.thumb<=3&&after.stretched<before.stretched,
              "inferred skin no longer reduces distortion");
    }
};
void verify(const std::filesystem::path& file){
    std::cout<<file.filename().string()<<'\n';
    CharacterImportOptions opt;
    check(!opt.stabilizeHandSkin,"unexpected opt-in");
    Character raw,actor,detailed;
    raw.load(file,opt);
    opt.stabilizeHandSkin=true;
    actor.load(file,opt);
    check(actor.vertices().size()==raw.vertices().size()&&actor.indices()==raw.indices(),
          "skin stabilization changed topology");
    opt.refineHandDetail=true;
    detailed.load(file,opt);
    Audit right(raw,actor,false),left(raw,actor,true);
    for(int k=0;k<=12;++k){
        CharacterPose p{};
        const float s=float(k%7)/6;
        p.leftGrip=p.rightGrip=s;
        if(k>=7)for(int sign:{-1,1}){
            auto& t=sign<0?p.leftThumb:p.rightThumb;
            auto a=vec3(1.49f-.46f*s,sign*(.29f-.29f*s),sign*(-.9f+1.98f*s));
            t={glm::angleAxis(glm::length(a),glm::normalize(a)),1,.70f};
        }
        raw.update(p);
        actor.update(p);
        detailed.update(p);
        check(actor.skinMatrices()==detailed.skinMatrices(),"detail changed skinning");
        for(auto* audit:{&right,&left}){
            audit->sample(raw,actor,k);
            for(auto id:audit->ids)
                check(actor.surfacePoint(id)==detailed.surfacePoint(id),"original geometry changed with detail");
        }
    }
    right.report();
    left.report();
}
}
int main(int argc,char** argv)try{
    check(argc==2,"missing assets directory");
    const std::filesystem::path root(argv[1]);
    for(auto model:{"studio.glb","companion.glb"})verify(root/model);
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
