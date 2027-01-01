#include "Internal.hpp"

namespace studio {
using namespace rig;
namespace {
// Forward flexion around the thigh pivot moves a bind vertex by
// -sin(a)*y - (1-cos(a))*z along +Z. Only one side of this plane is
// compressed into the torso. Project that side back out with a helper
// skin matrix. The displacement is continuous at the hinge plane.
constexpr float probeAngle=1.24f;
struct Probe {
    vec3 position,normal,folded,foldedNormal;
};
bool reversed(const Probe& a,const Probe& b,const Probe& c) {
    auto initial=glm::cross(b.position-a.position,c.position-a.position);
    auto folded=glm::cross(b.folded-a.folded,c.folded-a.folded);
    return glm::dot(initial,a.normal+b.normal+c.normal)*glm::dot(folded,a.foldedNormal+b.foldedNormal+c.foldedNormal)<0;
}
} // namespace

void CharacterBuilder::prepareWaist() {
    if(!options.stabilizeWaist||pelvisJoint==none||!legs[0].available()||!legs[1].available())return;
    const auto pelvis=mat3(nodes[pelvisJoint].bind);
    if(std::abs(glm::determinant(pelvis))<1.e-14f)return;
    const mat3 frame=glm::mat3_cast(glm::angleAxis(facing,Y));
    waist.toPelvis=glm::inverse(pelvis)*glm::transpose(frame);
    vec3 pivot{};
    for(int i=0;i<2;++i) {
        const auto& hip=nodes[legs[i].hip];
        if(std::abs(glm::determinant(mat3(hip.bind)))<1.e-14f)return;
        pivot+=.5f*position(hip.bind);
        waist.up[i]=glm::inverse(mat3(hip.bind))*Y;
    }
    if(spine!=none&&std::abs(glm::determinant(mat3(nodes[spine].bind)))>1.e-14f)
        waist.chestUp=glm::inverse(mat3(nodes[spine].bind))*Y;

    // Probe the actual skin weights and mesh under a symmetric squat before
    // allocating any runtime slots. A naturally isolated shirt needs nothing.
    std::vector<int> side(slots.size(),none);
    for(size_t i=0;i<slots.size();++i)for(int k=0;k<2;++k)
        if(slots[i].node==legs[k].hip)side[i]=k;
    std::vector<int> lookup(vertices.size(),none);
    std::vector<Probe> probes;
    const quat flex=glm::angleAxis(-probeAngle,X);
    for(size_t i=0;i<vertices.size();++i) {
        const auto& v=vertices[i];
        float w=0;
        for(int k=0;k<4;++k)if(v.joints[k]<side.size()&&side[v.joints[k]]!=none)w+=v.weights[k];
        if(w<=0)continue;
        mat4 skin(0);
        for(int k=0;k<4;++k)if(v.weights[k]>0&&v.joints[k]<slots.size())
            skin+=palette[v.joints[k]]*v.weights[k];
        const vec3 p=frame*(vec3(skin*v.position)-pivot);
        if(std::abs(p.x)>.11f*nativeHeight||p.z<.03f*nativeHeight||
           p.y<-.025f*nativeHeight||p.y>.17f*nativeHeight)continue;
        const vec3 n=unit(frame*mat3(skin)*vec3(v.normal),Z);
        lookup[i]=int(probes.size());
        probes.push_back({p,n,glm::mix(p,flex*p,w),glm::mix(n,flex*n,w)});
    }
    if(probes.size()<32)return;
    for(size_t i=0;i+2<indices.size();i+=3) {
        int a=lookup[indices[i]],b=lookup[indices[i+1]],c=lookup[indices[i+2]];
        if(a==none||b==none||c==none)continue;
        ++waist.tested;
        if(reversed(probes[a],probes[b],probes[c]))++waist.folded;
    }
    if(waist.tested<64)return;
    waist.strength=.90f*glm::smoothstep(.01f,.045f,float(waist.folded)/float(waist.tested));
    if(waist.strength<=0)return;

    const vec3 normal=glm::transpose(frame)*vec3{0,std::sin(probeAngle),1-std::cos(probeAngle)};
    const vec4 hinge{normal,-glm::dot(normal,pivot)};
    std::vector<int> helper(slots.size(),none);
    for(auto& v:vertices)for(int k=0;k<4;++k) {
        const auto j=v.joints[k];
        if(v.weights[k]<=0||j>=slots.size()||side[j]==none)continue;
        const auto plane=glm::transpose(palette[j])*hinge;
        if(glm::dot(plane,v.position)<=0)continue;
        if(helper[j]==none) {
            helper[j]=int(slots.size()+extra.size()+waist.helpers.size());
            waist.helpers.push_back({j,side[j],plane});
        }
        v.joints[k]=uint32_t(helper[j]);
    }
}

void Character::Data::updateWaist() {
    if(asset->waist.helpers.empty())return;
    const auto actor=mat3(world[asset->pelvisJoint])*asset->waist.toPelvis;
    const bool regular=std::abs(glm::determinant(actor))>1.e-16f;
    vec2 angle(0);
    float lean=0;
    if(regular) {
        const auto inverse=glm::inverse(actor);
        for(int i=0;i<2;++i) {
            const auto up=inverse*mat3(world[asset->legs[i].hip])*asset->waist.up[i];
            angle[i]=std::atan2(-up.z,up.y);
        }
        if(asset->spine!=none&&glm::dot(asset->waist.chestUp,asset->waist.chestUp)>0) {
            const auto up=inverse*mat3(world[asset->spine])*asset->waist.chestUp;
            lean=std::clamp(std::atan2(up.z,up.y),-.15f,.65f);
        }
    }
    // Bilateral compression, including forward torso lean, distinguishes a
    // squat from a running leg swing. Identical matrices outside the active
    // interval keep standing poses and ordinary locomotion bit-for-bit intact.
    const float closure=std::min(angle.x,angle.y)+.6f*std::max(0.f,lean);
    const float amount=asset->waist.strength*glm::smoothstep(.5f,1.05f,closure);
    const vec4 direction{actor*(Z+Y*(.08f-.55f*std::sin(lean))),0};
    for(size_t i=0;i<asset->waist.helpers.size();++i) {
        const auto& h=asset->waist.helpers[i];
        auto& dst=palette[asset->slots.size()+asset->extra.size()+i];
        dst=palette[h.slot];
        const float rate=amount*glm::smoothstep(.30f,1.13f,angle[h.side]+lean);
        if(rate>0)dst+=glm::outerProduct(direction*rate,h.plane);
    }
}
} // namespace studio
