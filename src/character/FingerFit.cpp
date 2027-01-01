#include "FingerFit.hpp"
#include "Internal.hpp"
#include "Animation.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace studio {
namespace {
using glm::vec3;
constexpr int steps=16,plateSteps=10;
constexpr float rest=.06f;
constexpr float poseHeight=1.72f;
constexpr float infinity=1.e6f;
ThumbPose opposition(bool left,float s,float w) {
    const auto hand=left?-1.f:1.f;
    // Swing around the outside of the object during opposition. Slerping
    // directly from rest can put the thumb through a ball at half weight.
    const auto arc=vec3(.56f,.80f*hand,-.65f*hand)*(1-w);
    auto v=vec3{1.49f-.46f*s,hand*(.29f-.29f*s),hand*(-.90f+1.98f*s)}+arc;
    return {glm::angleAxis(std::min(2.8f,glm::length(v)),glm::normalize(v)),w,.70f};
}
// Each row follows one anatomical pad vertex in the palm frame of a
// 1.72 m actor. Sample once at load time and retain only vertices that
// support common tangents or small spheres over the full closure range.
// The approximation proposes a pose. HandProbe checks the entire mesh.
using Curve=std::array<vec3,steps+1>;
struct Sweep {
    std::vector<vec3> balls,plates;
    std::span<const vec3> samples(int k,bool sphere)const{
        const auto& points=sphere?balls:plates;
        auto count=points.size()/(sphere?steps+1:plateSteps+1);
        return std::span<const vec3>(points).subspan(size_t(k)*count,count);
    }
    void select(std::span<const Curve> points,bool left){
        if(points.empty())return;
        std::vector<bool> active(points.size());
        const float side=left?-1.f:1.f;
        for(int k=0;k<=steps;k+=4){
            for(float x:{-.56f,0.f,.56f})for(float y:{-.6f,-.22f,0.f,.22f,.6f}){
                vec3 n{side*x,y,1};
                size_t pick=0;
                float high=-infinity;
                for(size_t i=0;i<points.size();++i){
                    const float d=glm::dot(points[i][k],n);
                    if(d>high){high=d;pick=i;}
                }
                active[pick]=true;
            }
            for(float x:{-.014f,0.f,.017f,.032f})for(float y:{.02f,.043f,.07f})
            for(float z:{.033f,.054f,.082f}){
                vec3 center{side*x,y,z};
                size_t pick=0;
                float low=infinity;
                for(size_t i=0;i<points.size();++i){
                    const auto q=points[i][k]-center;
                    const float d=glm::dot(q,q);
                    if(d<low){low=d;pick=i;}
                }
                active[pick]=true;
            }
        }
        balls.reserve(std::ranges::count(active,true)*(steps+1));
        for(int k=0;k<=steps;++k)
            for(size_t i=0;i<active.size();++i)if(active[i])balls.push_back(points[i][k]);
    }
    // For a finite plate the highest point on a finger may miss the rim.
    // Retain trajectories on the front envelope clipped at several rim angles
    // and depths. Interior edge samples never enter the spherical fit.
    void selectPlate(std::span<const Curve> points) {
        if(points.empty())return;
        struct Peak {
            float score=-infinity;
            size_t index{};
            void add(float value,size_t id){
                if(value>score){score=value;index=id;}
            }
        };
        constexpr int cuts=28;
        std::vector<uint8_t> active(points.size());
        for(int k=0;k<=steps/2;k+=4){
            for(float x:{-.56f,0.f,.56f})for(float y:{-.6f,-.22f,0.f,.22f,.6f}){
                Peak top;
                for(size_t i=0;i<points.size();++i)top.add(glm::dot(points[i][k],vec3(x,y,1)),i);
                active[top.index]=1;
            }
            for(float slope:{-.35f,0.f,.35f}){
                // Maximize z - 1.5 * max(0, y + slope*x - cut) for each
                // cut in one prefix/suffix sweep over the binned supports.
                Peak high[cuts+1],beyond[cuts+1];
                for(size_t i=0;i<points.size();++i){
                    auto v=points[i][k];
                    const float u=v.y+slope*v.x;
                    const int bin=int(std::clamp(std::ceil((u-.052f)/.003f),0.f,float(cuts)));
                    high[bin].add(v.z,i);
                    beyond[bin].add(v.z-1.5f*u,i);
                }
                for(int j=cuts-1;j>=0;--j)beyond[j].add(beyond[j+1].score,beyond[j+1].index);
                Peak inside;
                for(int j=0;j<cuts;++j){
                    inside.add(high[j].score,high[j].index);
                    const auto& outside=beyond[j+1];
                    const float edge=.052f+.003f*j;
                    active[outside.score+1.5f*edge>inside.score?outside.index:inside.index]=1;
                }
            }
        }
        plates.reserve(std::ranges::count(active,uint8_t(1))*(plateSteps+1));
        for(int k=0;k<=plateSteps;++k){
            const auto start=plates.size();
            for(size_t i=0;i<active.size();++i)if(active[i])plates.push_back(points[i][k]);
            std::ranges::sort(std::span<vec3>(plates).subspan(start),[](vec3 a,vec3 b){return a.z>b.z;});
        }
    }
};
struct Shape {
    vec3 center,half;
    glm::mat3 axes;
    float radius,release;
    vec3 face{};
    float offset{};
    float gap(vec3 p,bool support=false,float best=infinity)const{
        const auto v=p-center;
        if(radius>0)return glm::length(v)-radius;
        const auto q=glm::abs(axes*v)-half;
        auto plane=std::max({q.x,q.y,q.z});
        // The largest plane is a lower bound before the edge guard.
        if(plane>=best+.0007f)return best;
        const float second=std::max(std::min(q.x,q.y),std::min(std::max(q.x,q.y),q.z));
        float distance=second>0?glm::length(glm::max(q,vec3(0))):plane;
        if(support){
            // Account for an edge passing between sparse pad support points.
            // The second nearest plane distinguishes a rim from a broad face.
            distance-=.00031f*glm::smoothstep(-.032f,-.014f,second)+.0003f*glm::smoothstep(-.008f,-.002f,second);
        }
        return distance;
    }
    float distance(const Sweep& sweep,int k)const{
        float best=infinity;
        if(radius>0){
            for(const auto& p:sweep.samples(k,true)){
                const auto delta=p-center;
                best=std::min(best,glm::dot(delta,delta));
            }
            return std::sqrt(best)-radius;
        }
        for(auto v:sweep.samples(k,false)){
            if(glm::dot(face,v)+offset<best+.0007f)best=std::min(best,gap(v,true,best));
        }
        return best;
    }
    float solve(const Sweep& sweep,int d,float home)const{
        // Use the first contact along the curl, even when the fingertip
        // would eventually pass through the far side of a small sphere.
        // A miss falls back to a relaxed pose rather than full flexion.
        const float target=radius>0?(d==0?.00070f:.00052f):.00038f+release;
        const int limit=radius>0?steps:plateSteps;
        float previous=distance(sweep,0);
        if(previous<=target)return 0;
        float closest=previous;
        int best=0;
        for(int k=1;k<=limit;++k){
            const auto now=distance(sweep,k);
            if(previous>target&&now<=target){
                const float x=std::clamp((previous-target)/std::max(.000001f,previous-now),0.f,1.f);
                return (k-1+x)/steps;
            }
            if(now<closest){closest=now;best=k;}
            previous=now;
        }
        const float near=radius>0?1.f-glm::smoothstep(.001f,.017f,closest):1.f-glm::smoothstep(.001f,.028f,closest-release);
        const float relaxed=radius>0?(d==0?.64f:.51f+.047f*d):std::min(home+.042f,.17f);
        return glm::mix(relaxed,float(best)/steps,near);
    }
};
}
struct FingerFit::Data {
    std::shared_ptr<const CharacterAsset> asset;
    std::array<Sweep,5> pads;
    bool left,supported{};
    Data(const Character& actor,bool side):asset(actor.data().asset),left(side){
        // Native animated finger chains may have joint tracks that are not
        // represented in the scalar finger mask. Leave these rigs intact.
        if(!actor.oppositionSlots(side)||!asset->arms[left].fingers.empty())return;
        auto model=actor.instance();
        auto triangles=model.handTriangles(left);
        if(triangles.empty())return;
        // Negative slots distinguish unseen vertices from discarded webbing.
        std::vector<int> rev(model.vertices().size(),-2);
        std::array<std::vector<uint32_t>,5> vertices;
        std::array<std::vector<Curve>,5> all;
        const auto restPalm=left?model.leftHand():model.rightHand();
        const auto restInv=glm::conjugate(left?model.leftPalmRotation():model.rightPalmRotation());
        for(auto f:triangles)for(auto id:{f.x,f.y,f.z})if(rev[id]==-2){
            rev[id]=-1;
            const int d=model.handDigit(id,left);
            if(d>=0&&d<5){
                const auto q=restInv*(model.surfacePoint(id)-restPalm);
                if(q.y>=(d==0?.026f:.057f)){
                    if(d>0)rev[id]=int(vertices[d].size());
                    vertices[d].push_back(id);
                }
            }
        }
        for(int d=0;d<5;++d)all[d].resize(vertices[d].size());
        for(int k=0;k<=steps;++k){
            const float s=float(k)/steps;
            CharacterPose p{};
            auto& controls=left?p.leftFingers:p.rightFingers;
            (left?p.leftGrip:p.rightGrip)=rest;
            for(int d=1;d<5;++d)controls[d]=s;
            (left?p.leftThumb:p.rightThumb)=opposition(left,s,1);
            model.update(p);
            const auto palm=left?model.leftHand():model.rightHand();
            const auto inv=glm::conjugate(left?model.leftPalmRotation():model.rightPalmRotation());
            for(int d=0;d<5;++d)for(size_t i=0;i<vertices[d].size();++i)
                all[d][i][k]=inv*(model.surfacePoint(vertices[d][i])-palm);
        }
        for(int d=0;d<5;++d)pads[d].select(all[d],left);
        // Add intermediate positions on long triangle edges to catch a
        // slanted plate crossing between two sparse pad vertices.
        for(auto t:triangles){
            for(int k=0;k<3;++k){
                uint32_t a=t[k],b=t[(k+1)%3];
                if(a>=b||rev[a]<0||rev[b]<0)continue;
                const int d=model.handDigit(a,left);
                if(d<=0||model.handDigit(b,left)!=d)continue;
                const auto x=all[d][rev[a]],y=all[d][rev[b]];
                if(glm::length(x[0]-y[0])<.0015f)continue;
                for(float f:{.25f,.5f,.75f}){
                    Curve curve{};
                    for(int j=0;j<=plateSteps;++j)curve[j]=glm::mix(x[j],y[j],f);
                    all[d].push_back(curve);
                }
            }
        }
        for(int d=1;d<5;++d)pads[d].selectPlate(all[d]);
        supported=std::ranges::all_of(pads,[](const Sweep& pad){return !pad.balls.empty();});
    }
};
void FingerFit::bind(const Character& actor,bool left){
    if(data_&&data_->asset==actor.data().asset&&data_->left==left)return;
    data_=std::make_shared<Data>(actor,left);
}
size_t FingerFit::storageBytes()const noexcept{
    if(!data_)return 0;
    size_t bytes=sizeof(Data);
    for(auto& pad:data_->pads)bytes+=(pad.balls.capacity()+pad.plates.capacity())*sizeof(vec3);
    return bytes;
}
bool FingerFit::available()const noexcept{
    return data_&&data_->supported;
}

bool FingerFit::apply(const Character& actor,const Animation& clips,CharacterPose& pose,const ContactObject& object,
                      float weight,bool explicitGrip,float excessGap)const{
    FingerControls bends{-1,-1,-1,-1,-1};
    ThumbPose oppositionPose;
    bool changed=false;
    if(!std::isfinite(weight)||weight<0||weight>1)throw std::invalid_argument("invalid fit weight");
    if(!std::isfinite(excessGap)||excessGap<0)throw std::invalid_argument("invalid fit separation");
    if(!data_||weight==0||pose.bindPose||explicitGrip)return false;
    const auto& data=*data_;
    if(data.asset!=actor.data().asset)throw std::invalid_argument("finger fit needs matching topology");
    if(!data.supported)return false;
    const auto finite=[](vec3 a){return std::isfinite(a.x)&&std::isfinite(a.y)&&std::isfinite(a.z);};
    if(!finite(object.position)||!std::isfinite(pose.height)||pose.height<=0||
       !std::isfinite(object.radius)||object.radius<0)
        throw std::invalid_argument("invalid finger fit body");
    if(!object.radius&&(!finite(object.half)||glm::any(glm::lessThanEqual(object.half,vec3(0)))||
       !std::isfinite(glm::length(object.rotation))||std::abs(glm::length(object.rotation)-1)>.0003f))
        throw std::invalid_argument("invalid finger fit box");
    const bool left=data.left;
    const auto palm=left?actor.leftHand():actor.rightHand();
    const auto inv=glm::conjugate(left?actor.leftPalmRotation():actor.rightPalmRotation());
    const float scale=poseHeight/pose.height;
    const auto radius=object.radius*scale;
    Shape shape{inv*(object.position-palm)*scale,object.half*scale,
                radius>0?glm::mat3(1):glm::transpose(glm::mat3_cast(inv*glm::normalize(object.rotation))),radius,0};
    // Extra separation belongs to the withdrawal, not to the intended gap.
    // Move the plate curl target with the retreating palm before fading.
    shape.release=std::min(excessGap*scale,.06f);
    float near=infinity;
    for(auto y:{.01f,.046f,.085f})near=std::min(near,shape.gap(vec3(0,y,0)));
    if(near>=.089f)return false;
    const vec3 origin(0,glm::clamp(shape.center.y,.01f,.085f),0);
    auto delta=shape.center-origin;
    if(radius==0)delta+=glm::transpose(shape.axes)*glm::clamp(shape.axes*(-delta),-shape.half,shape.half);
    // Fade a far, dorsal or out-of-scale contact without carrying state
    // between frames. All distances above are in the calibrated palm frame.
    const float facing=glm::smoothstep(.22f,.68f,delta.z/std::max(.0001f,glm::length(delta)));
    const float domain=radius>0?glm::smoothstep(.012f,.020f,radius)*(1-glm::smoothstep(.060f,.085f,radius)):1;
    const auto amount=weight*facing*domain*(1-glm::smoothstep(.041f,.089f,near))*
        (1-glm::smoothstep(.001f,.050f,shape.release));
    if(amount<=0)return false;
    if(radius==0){
        // Any signed plane is a lower bound on distance to the entire box.
        // Pick the most useful one at the center of the pad workspace.
        const auto local=shape.axes*(vec3(0,.063f,0)-shape.center);
        const auto q=glm::abs(local)-shape.half;
        const int k=q.x>q.y?(q.x>q.z?0:2):(q.y>q.z?1:2);
        shape.face=glm::transpose(shape.axes)[k]*std::copysign(1.f,local[k]);
        shape.offset=-glm::dot(shape.face,shape.center)-shape.half[k];
    }
    const auto& controls=left?pose.leftFingers:pose.rightFingers;
    const float home=left?pose.leftGrip:pose.rightGrip;
    for(int d=0;d<5;++d){
        if(controls[d]>=0||clips.hasFingerTrack(left,d))continue;
        if(d==0&&(shape.radius==0||(left?pose.leftThumb:pose.rightThumb).weight>0))continue;
        const float s=shape.solve(data.pads[d],d,home);
        if(d==0)oppositionPose=opposition(left,s,amount);
        else bends[d]=s;
        changed=true;
    }
    // Limit adjacent differences and extreme flexion before blending.
    // Applying these limits after blending would jump at zero influence.
    for(int i=1;i<5;++i)if(bends[i]>=0){
        bends[i]=std::min(i==4?.81f:i==1?.855f:.89f,bends[i]);
        for(int j=1;j<5;++j)if(bends[j]>=0)
            bends[i]=std::min(bends[i],bends[j]+.14f*std::abs(i-j));
    }
    if(!changed)return false;
    auto& request=left?pose.leftFingers:pose.rightFingers;
    for(int d=1;d<5;++d)if(bends[d]>=0)request[d]=glm::mix(home,bends[d],amount);
    if(oppositionPose.weight>0)(left?pose.leftThumb:pose.rightThumb)=oppositionPose;
    return true;
}
} // namespace studio
