#include "PressureProbe.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace studio {
namespace {
using glm::vec3;
using glm::uvec3;
using glm::vec4;
constexpr float calibratedPreload=.00138f;
constexpr float extent=.014f,knee=.00057f,contactSlope=.12f;
constexpr float startGuard=.000043f,limitGuard=.00055f;
constexpr uint32_t missing=~0u;

bool finite3(vec3 p){return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}
float squared(vec3 p){return glm::dot(p,p);}
struct Warp {
    vec3 axis{};
    float distance{},stretch=1,scale=1;
};
Warp warp(vec3 v,const PressurePacket& packet){
    const float radius=packet.sphere.w,preload=packet.law.x,guard=packet.law.y;
    const float slope=packet.law.z,range=packet.law.w;
    const float width=packet.profile.x,amount=packet.profile.y;
    const float rr=squared(v),cap=radius+range;
    if(!packet.active()||rr>=cap*cap||rr<=1.e-14f)return {};
    const float r=std::sqrt(rr),gap=r-radius;
    const auto u=std::max(0.f,1.f-gap*gap/(range*range));
    const float free=gap-preload*u*u*u;
    const float stop=guard+slope*gap;
    const float k=std::max(0.f,width-std::abs(free-stop));
    const float bound=std::max(free,stop)+.25f*k*k/width;
    const float blend=std::clamp(.5f+.5f*(free-stop)/width,0.f,1.f);
    const float derivative=1.f+6*preload*u*u*gap/(range*range);
    const float stretch=glm::mix(1.f,glm::mix(slope,derivative,blend),amount);
    const float move=(bound-gap)*amount;
    return {v/r,move,stretch,1+move/r};
}

// Minimum distance from a triangle to a sphere centre. Use local vectors,
// including the interior of each face. Vertex-only distances miss chord cuts.
float edge(vec3 a,vec3 d){
    const auto t=std::clamp(-glm::dot(a,d)/std::max(1.e-18f,squared(d)),0.f,1.f);
    return squared(a+t*d);
}
float distance2(vec3 a,vec3 b,vec3 c){
    const auto ab=b-a,bc=c-b,ca=a-c;
    auto n=glm::cross(ab,c-a);
    const float nn=squared(n);
    if(nn>1.e-22f&&glm::dot(n,glm::cross(ab,-a))>=0&&glm::dot(n,glm::cross(bc,-b))>=0&&
       glm::dot(n,glm::cross(ca,-c))>=0){
        const float d=glm::dot(n,a);
        return d*d/nn;
    }
    return std::min({edge(a,ab),edge(b,bc),edge(c,ca)});
}

struct SkinRegion {
    std::vector<uint32_t> vertices;
    std::vector<uvec3> faces;
    std::vector<vec3> raw,deformed;
    void build(size_t count,std::span<const uvec3> topology){
        std::vector<uint32_t> compact(count,missing);
        faces.reserve(topology.size());
        for(auto f:topology){
            for(int j=0;j<3;++j){
                auto& slot=compact.at(f[j]);
                if(slot==missing){slot=uint32_t(vertices.size());vertices.push_back(f[j]);}
                f[j]=slot;
            }
            faces.push_back(f);
        }
        raw.resize(vertices.size());
        deformed.resize(vertices.size());
    }
    void pose(const Character& actor,vec3 center){
        for(size_t i=0;i<vertices.size();++i)raw[i]=actor.surfacePoint(vertices[i])-center;
    }
    void apply(const PressurePacket& packet){
        for(size_t i=0;i<raw.size();++i){
            const auto w=warp(raw[i],packet);
            deformed[i]=raw[i]+w.axis*w.distance;
        }
    }
    static float dist2(uvec3 f,const std::vector<vec3>& v){return distance2(v[f.x],v[f.y],v[f.z]);}
    float gap(const std::vector<vec3>& points,float radius)const{
        float best=std::numeric_limits<float>::infinity();
        for(auto f:faces)best=std::min(best,dist2(f,points));
        return std::sqrt(best)-radius;
    }
};
struct Reference {
    vec3 sphere{};
    std::array<vec3,5> tips{};
};
PressurePacket request(const PressureInput& in){
    return {{in.center,in.radius},{in.preload,startGuard,contactSlope,extent},{knee,in.amount,0,0}};
}
}

PressureVertex applyPressure(PressureVertex p,const PressurePacket& packet){
    const auto w=warp(p.position-vec3(packet.sphere),packet);
    if(w.distance==0&&w.stretch==1)return p;
    p.position+=w.axis*w.distance;
    // Principal stretches of a radial deformation give J and inverse(J)^T.
    if(squared(p.normal)>1.e-20f)p.normal=glm::normalize(p.normal+w.axis*(glm::dot(p.normal,w.axis)*(w.scale/w.stretch-1)));
    if(squared(p.tangent)>1.e-20f)p.tangent=glm::normalize(p.tangent*w.scale+w.axis*(glm::dot(p.tangent,w.axis)*(w.stretch-w.scale)));
    return p;
}

struct PressureProbe::Data {
    Character identity;
    bool left{},sealed{},hasControls{};
    float radius{},scale{};
    SkinRegion all,reduced;
    std::vector<Reference> calibration;
    std::vector<uint8_t> nearShell,mask;
    std::array<uint32_t,5> tip{};
    std::vector<size_t> altered;
    bool customSkin{};

    float span(const Character& actor)const{
        return left?glm::distance(actor.leftElbow(),actor.leftWrist()):
                    glm::distance(actor.rightElbow(),actor.rightWrist());
    }
    Data(const Character& actor,bool side,float r):identity(actor.instance()),left(side),radius(r){
        if(!(std::isfinite(r)&&r>0))throw std::invalid_argument("Invalid pressure calibration radius");
        scale=span(identity);
        auto topology=identity.handTriangles(left);
        all.build(identity.vertices().size(),topology);
        nearShell.resize(all.faces.size());
        mask.resize(actor.vertices().size());
        tip.fill(missing);
        const auto palm=left?identity.leftHand():identity.rightHand();
        std::array<float,5> longest{};
        for(auto i:all.vertices){
            mask[i]=1;
            auto finger=identity.handDigit(i,left);
            if(finger>=0&&finger<5){
                const float d=squared(identity.surfacePoint(i)-palm);
                if(d>longest[finger]){longest[finger]=d;tip[finger]=i;}
            }
            if(identity.vertices()[i].uv.w!=0)customSkin=true;
            if(!identity.morphDeltas().empty()){
                const auto range=identity.morphRanges()[i];
                for(uint32_t j=range.x;j<range.x+range.y;++j)
                    altered.push_back(size_t(identity.morphDeltas()[j].position.w));
            }
        }
        std::sort(altered.begin(),altered.end());
        altered.erase(std::unique(altered.begin(),altered.end()),altered.end());
        hasControls=std::ranges::find(tip,missing)==tip.end();
    }
    Reference describe(const Character& actor,vec3 center)const{
        const auto palm=left?actor.leftHand():actor.rightHand();
        auto transform=glm::conjugate(left?actor.leftPalmRotation():actor.rightPalmRotation());
        Reference pose;
        pose.sphere=transform*(center-palm);
        for(int j=0;j<5;++j)if(tip[j]!=missing)
            pose.tips[j]=transform*(actor.surfacePoint(tip[j])-palm);
        return pose;
    }
    void check(const Character& c)const{
        if(!identity.sharesAsset(c))throw std::invalid_argument("Pressure probe must be rebound after an asset change");
    }
    PressureFallback assess(const Character& actor,const PressureInput& in)const{
        if(in.exact)return PressureFallback::Requested;
        if(in.directed)return PressureFallback::Directed;
        if(std::abs(in.radius-radius)>.000001f)return PressureFallback::Radius;
        if(in.preload>calibratedPreload)return PressureFallback::Load;
        if(scale<.001f||std::abs(span(actor)-scale)>.002f*scale)return PressureFallback::Scale;
        if(!hasControls||calibration.size()<3||reduced.faces.empty()||reduced.faces.size()>=all.faces.size())
            return PressureFallback::Uncalibrated;
        // Hand-specific morphs and corrective weights invalidate the training envelope.
        if(customSkin&&actor.sleeveBlend()[left?1:0]>0)return PressureFallback::Pose;
        for(auto i:altered)if(actor.morphWeights()[i]!=0)return PressureFallback::Pose;
        const auto pose=describe(actor,in.center);
        const auto angle=pose.sphere.z/std::max(.0001f,glm::length(pose.sphere));
        if(angle<.7f)return PressureFallback::Pose;
        // Finger articulation, hand size and the prop in the palm's local
        // frame all matter. A direct wrist rotation can put the prop against
        // an unobserved side of a finger even for the original radius.
        const float shell=std::max(.006f,radius*.17f);
        for(const auto& sample:calibration){
            if(squared(sample.sphere-pose.sphere)>shell*shell)continue;
            float movement=0;
            for(int j=0;j<5;++j)movement=std::max(movement,squared(sample.tips[j]-pose.tips[j]));
            if(movement<.018f*.018f)return PressureFallback::None;
        }
        return PressureFallback::Pose;
    }
    PressureResult solve(const Character& actor,const PressureInput& in,PressureFallback reason){
        PressureResult out;
        const bool sparse=reason==PressureFallback::None;
        auto& region=sparse?reduced:all;
        out.path=sparse?PressurePath::Sparse:PressurePath::Full;
        out.fallback=reason;
        out.vertices=uint32_t(region.vertices.size());out.triangles=uint32_t(region.faces.size());
        region.pose(actor,in.center);
        out.initialGap=out.finalGap=region.gap(region.raw,in.radius);
        // A local compression never substitutes for correcting an invalid
        // grasp. Unsupported pressure or geometry leaves the base pose intact.
        if(out.initialGap<-.0001f||out.initialGap>.00039f)return out;
        const float fpe=std::numeric_limits<float>::epsilon()*8;
        const auto magnitude=std::max({1.f,std::abs(in.center.x),std::abs(in.center.y),std::abs(in.center.z),in.radius});
        const float margin=std::max(.000005f,fpe*magnitude);
        auto packet=request(in);
        for(uint32_t step=1;step<=5;++step){
            region.apply(packet);
            const float g=region.gap(region.deformed,in.radius);
            out.passes=step;
            if(g>=margin){
                out.finalGap=g;
                out.packet=packet;
                return out;
            }
            packet.law.y+=(margin+.000019f-g)/std::max(.12f,in.amount);
            if(packet.law.y>limitGuard)break;
        }
        return out;
    }
};

PressureProbe::PressureProbe()=default;
PressureProbe::~PressureProbe()=default;
PressureProbe::PressureProbe(PressureProbe&&) noexcept=default;
PressureProbe& PressureProbe::operator=(PressureProbe&&) noexcept=default;

void PressureProbe::bind(const Character& actor,bool left,float radius){
    data_=std::make_unique<Data>(actor,left,radius);
}
void PressureProbe::observe(const Character& actor,vec3 center){
    if(!data_||data_->sealed)throw std::logic_error("Pressure observation outside calibration");
    if(!finite3(center))throw std::invalid_argument("Invalid pressure calibration center");
    auto& d=*data_;
    d.check(actor);
    auto& full=d.all;
    full.pose(actor,center);
    if(full.gap(full.raw,d.radius)>.00039f)return;
    d.calibration.push_back(d.describe(actor,center));
    full.apply(request({center,d.radius,1}));
    const float shell=d.radius+.00028f;
    for(size_t i=0;i<full.faces.size();++i)if(!d.nearShell[i]&&
       SkinRegion::dist2(full.faces[i],full.deformed)<=shell*shell)d.nearShell[i]=1;
}
void PressureProbe::seal(){
    if(!data_)throw std::logic_error("Pressure calibration requires an asset");
    auto& d=*data_;
    if(d.sealed)return;
    std::vector<uvec3> faces;
    for(size_t i=0;i<d.all.faces.size();++i)if(d.nearShell[i]){
        auto f=d.all.faces[i];
        for(int j=0;j<3;++j)f[j]=d.all.vertices[f[j]];
        faces.push_back(f);
    }
    SkinRegion region;
    if(!faces.empty())region.build(d.identity.vertices().size(),faces);
    d.reduced=std::move(region);
    d.nearShell.clear();
    d.sealed=true;
}
bool PressureProbe::ready()const noexcept{return data_&&data_->sealed&&!data_->all.faces.empty();}
std::span<const uint32_t> PressureProbe::vertices()const noexcept{
    if(!data_)return {};
    return data_->all.vertices;
}
glm::vec3 PressureProbe::point(const Character& actor,uint32_t index,const PressurePacket& packet)const{
    if(!packet.active()||!ready())return actor.surfacePoint(index);
    data_->check(actor);
    const bool affected=data_->mask.at(index)!=0;
    auto p=actor.surfacePoint(index);
    if(affected){
        const auto w=warp(p-vec3(packet.sphere),packet);
        p+=w.axis*w.distance;
    }
    return p;
}
size_t PressureProbe::sparseVertices()const noexcept{return data_?data_->reduced.vertices.size():0;}
size_t PressureProbe::sparseTriangles()const noexcept{return data_?data_->reduced.faces.size():0;}

PressureResult PressureProbe::sample(const Character& actor,const PressureInput& in){
    if(!ready()||in.amount==0||in.preload==0)return {};
    if(!finite3(in.center)||!std::isfinite(in.radius)||!std::isfinite(in.amount)||!std::isfinite(in.preload)||
       in.radius<=0||in.amount<0||in.amount>1||in.preload<0)throw std::invalid_argument("Invalid pressure input");
    auto& d=*data_;
    d.check(actor);
    if(in.preload>.0022f||in.radius<.015f){
        PressureResult out;out.fallback=PressureFallback::Unsafe;
        return out;
    }
    const auto mode=d.assess(actor,in);
    auto out=d.solve(actor,in,mode);
    // A reduced set with no near face, marginal contact, or an unusually
    // large chord correction is insufficient evidence. Check the whole hand.
    if(mode==PressureFallback::None&&(!out.packet.active()||out.initialGap>.00022f||
       out.initialGap<-.00005f||out.packet.law.y>.00030f)){
        out=d.solve(actor,in,PressureFallback::Coverage);
    }
    return out;
}
} // namespace studio
