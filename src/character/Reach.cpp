#include "Internal.hpp"

namespace studio {
using namespace rig;

// Locate a shared upper trunk by hierarchy, even when the asset numbers its
// spine from the neck down. No correction is allowed to move the pelvis or legs.
void CharacterBuilder::prepareReach(){
    if(pelvisJoint==none||!arms[0].available()||!arms[1].available())return;
    auto contains=[&](int i,int j){
        return i!=none&&j!=none&&nodes[i].begin<=nodes[j].begin&&nodes[j].begin<nodes[i].end;
    };
    auto top=nodes[arms[0].upper].parent;
    while(top!=none&&!contains(top,arms[1].upper))top=nodes[top].parent;
    if(top==none||top==pelvisJoint||!contains(pelvisJoint,top))return;
    auto bottom=top;
    while(nodes[bottom].parent!=pelvisJoint)bottom=nodes[bottom].parent;
    for(const auto& leg:legs)if(contains(bottom,leg.hip))return;
    reachChain.low=bottom;
    reachChain.high=top;
    for(int i=0;i<2;++i){
        auto j=arms[i].clavicle;
        if(contains(top,j)&&contains(j,arms[i].upper)&&!contains(j,arms[1-i].upper)&&
           !contains(j,head)&&j!=arms[i].upper)reachChain.clavicle[i]=j;
    }
}

namespace {
quat rotation(vec3 v){
    const float a=glm::length(v);
    return a<tolerance?quat(1,0,0,0):glm::angleAxis(a,v/a);
}
vec3 cap(vec3 v,float limit){
    const float n=glm::length(v);
    return n<=limit?v:v*(limit/n);
}
struct ReachArm {
    vec3 base{},bone{},goal{};
    float distance{},weight{};
};
struct Row {
    vec3 trunk{},clavicle{};
    float error{},diagonal{1};
};
// At most two inequality constraints. A hand already within its workspace
// should consume no effort unless the other hand would pull it out. Solve the
// damped 2x2 dual, dropping a row when its multiplier would become negative.
vec2 multipliers(const Row& a,const Row& b){
    if(a.error<=0&&b.error<=0)return {};
    const float ab=glm::dot(a.trunk,b.trunk);
    const float x=std::max(0.f,a.error/a.diagonal),y=std::max(0.f,b.error/b.diagonal);
    if(ab*x>=b.error&&x>0)return {x,0};
    if(ab*y>=a.error&&y>0)return {0,y};
    const float det=a.diagonal*b.diagonal-ab*ab;
    return glm::max(vec2(a.error*b.diagonal-ab*b.error,b.error*a.diagonal-ab*a.error)/det,vec2(0));
}
}

void Character::Data::assistReach(const CharacterPose& p,quat frame){
    const auto& chain=asset->reachChain;
    if(chain.low==none)return;
    const auto& spec=p.reach;
    const auto origin=joint(chain.low);
    const quat inv=glm::conjugate(frame);
    const auto relative=[&](vec3 x){return inv*(x-origin);};
    const vec3 chest=relative(joint(chain.high));
    const float share=chain.low==chain.high?1.f:.68f;
    std::array<ReachArm,2> arms{};
    bool active=false;
    for(int i=0;i<2;++i){
        auto& arm=arms[i];
        arm.weight=saturate(i?p.leftWeight:p.rightWeight);
        if(arm.weight<=0)continue;
        const auto& a=asset->arms[i];
        const vec3 start=joint(a.upper),mid=joint(a.lower),end=joint(a.hand);
        const float reach=glm::distance(start,mid)+glm::distance(mid,end)+glm::distance(end,palm(a));
        const auto c=chain.clavicle[i];
        arm.base=relative(c==none?start:joint(c));
        arm.bone=relative(start)-arm.base;
        arm.goal=relative(i?p.leftTarget:p.rightTarget);
        const float initial=glm::distance(arm.goal,arm.base+arm.bone);
        const float comfortable=reach-std::min(reach*.3f,spec.reserve);
        arm.distance=comfortable;
        if(initial>comfortable){
            // A light partial IK cue must not drag a torso to its limit even
            // when a remote controller is metres beyond the workspace.
            arm.distance=initial-std::min(initial-comfortable,.32f*p.height)*arm.weight;
            active=true;
        }
    }
    if(!active)return;

    // The two rows share the trunk variables and have independent shoulder
    // columns. Work in normalized angular coordinates in the actor frame.
    const vec3 scale(spec.bend,spec.turn*.72f,spec.bend*.75f);
    const float damping=.008f*p.height;
    vec3 body{};
    std::array<vec3,2> collar{};
    for(int k=0;k<6;++k){
        const auto turn=rotation(body);
        const auto upper=rotation(share*body)*chest;
        Row rows[2]{};
        for(int i=0;i<2;++i){
            const auto& arm=arms[i];
            if(arm.weight<=0)continue;
            const vec3 bone=rotation(collar[i])*(turn*arm.bone);
            const vec3 shoulder=upper+turn*(arm.base-chest)+bone;
            const auto ray=arm.goal-shoulder;
            const float distance=glm::length(ray);
            if(distance<tolerance)continue;
            const vec3 n=ray/distance;
            const vec3 t=glm::cross(shoulder+(share-1)*upper,n);
            const vec3 c=glm::cross(bone,n);
            auto& row=rows[i];
            row.trunk=t*scale;
            row.clavicle=c*spec.shoulder;
            row.error=distance-arm.distance+glm::dot(t,body)+glm::dot(c,collar[i]);
            const float damp=damping/std::max(arm.weight,.0001f);
            row.diagonal=glm::dot(row.trunk,row.trunk)+glm::dot(row.clavicle,row.clavicle)+damp*damp;
        }
        const auto lambda=multipliers(rows[0],rows[1]);
        const vec3 v=(rows[0].trunk*lambda.x+rows[1].trunk*lambda.y)*scale;
        auto candidate=cap({v.x,0,v.z},spec.bend);
        candidate.y=std::clamp(v.y,-spec.turn,spec.turn);
        const auto step=k==0?1.f:.63f;
        body=glm::mix(body,candidate,step);
        for(int i=0;i<2;++i){
            const auto movement=cap(rows[i].clavicle*(spec.shoulder*lambda[i]),spec.shoulder);
            collar[i]=glm::mix(collar[i],movement,step);
        }
    }
    adjustment.torso=body*spec.weight;
    const auto apply=[&](int j,vec3 v){
        if(glm::dot(v,v)>tolerance*tolerance)rotate(j,rotation(frame*v));
    };
    apply(chain.low,share*adjustment.torso);
    if(share<1)apply(chain.high,(1-share)*adjustment.torso);
    for(int i=0;i<2;++i){
        adjustment.shoulders[i]=collar[i]*spec.weight;
        apply(chain.clavicle[i],adjustment.shoulders[i]);
    }
}
} // namespace studio
