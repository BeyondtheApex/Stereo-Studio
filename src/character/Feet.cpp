#include "Internal.hpp"

namespace studio {
using namespace rig;
namespace {
quat align(vec3 from,vec3 to) {
    from=unit(from,-Y); to=unit(to,from);
    const float dot=glm::dot(from,to);
    if(dot<-.999995f) return glm::angleAxis(3.14159265f,perpendicular(from));
    return glm::normalize(quat(1+dot,glm::cross(from,to)));
}
float lowerLimit(float a,float b,float blend) {
    const float x=std::max(0.f,blend-std::abs(a-b));
    return std::min(a,b)-x*x/(4*blend);
}
struct Goal {
    float upper{},lower{},weight{},reach{};
    vec3 target{};
    quat rotation{1,0,0,0};
};
}

void CharacterBuilder::prepareFoot(Leg& leg) {
    auto descendant=[&](int parent,int child) {
        return child!=none&&nodes[parent].begin<nodes[child].begin&&nodes[child].begin<nodes[parent].end;
    };
    const mat4& bind=nodes[leg.ankle].bind;
    const vec3 hip=position(nodes[leg.hip].bind),knee=position(nodes[leg.knee].bind),ankle=position(bind);
    if(!descendant(leg.hip,leg.knee)||!descendant(leg.knee,leg.ankle)||
       glm::distance(hip,knee)<nativeHeight*.025f||glm::distance(knee,ankle)<nativeHeight*.025f||
       std::abs(glm::determinant(mat3(bind)))<1.e-14f) {
        leg.hip=leg.knee=leg.ankle=leg.toe=none;
        return;
    }
    if(!descendant(leg.ankle,leg.toe))leg.toe=none;

    // Calibrate sole center and heading from the low part of the actual shoe.
    // Ankle origins are frequently several centimetres off the contact axis.
    const quat frame=glm::angleAxis(facing,Y);
    std::vector<vec3> footprint;
    vec3 mean{};
    float floorY=std::numeric_limits<float>::max();
    for(auto& vertex:vertices) {
        auto main=slots[vertex.joints[0]].node;
        if(main!=leg.knee&&!descendant(leg.knee,main))continue;
        vec3 pointInBind{};
        for(int k=0;k<4;++k)if(vertex.weights[k]>0)
            pointInBind+=vec3(palette[vertex.joints[k]]*vertex.position)*vertex.weights[k];
        const float h=(pointInBind.y-anchor.y)/nativeHeight;
        if(h>.11f)continue;
        if(h<=.024f) {
            auto p=frame*(pointInBind-anchor);
            footprint.push_back(p);
            mean+=p; floorY=std::min(floorY,p.y);
        }
        if(options.stabilizeFootwear) {
            // Some auto-rigs transfer motion of the shin into the flat outsole.
            // Preserve toe articulation and fade the correction up to the ankle.
            int shin=none,foot=none;
            for(int k=0;k<4;++k)if(vertex.weights[k]>0) {
                if(slots[vertex.joints[k]].node==leg.knee)shin=k;
                if(slots[vertex.joints[k]].node==leg.ankle)foot=k;
            }
            if(shin!=none&&foot!=none) {
                const float alpha=1-glm::smoothstep(.026f,.085f,h);
                const float transfer=vertex.weights[shin]*alpha;
                vertex.weights[shin]-=transfer;
                vertex.weights[foot]+=transfer;
            }
        }
    }
    vec3 center=frame*(ankle-anchor);
    center.y=0;
    vec3 forward=Z;
    if(leg.toe!=none) {
        vec3 ray=frame*(position(nodes[leg.toe].bind)-ankle);
        ray.y=0;forward=unit(ray,Z);
        center+=.3f*ray;
    }
    if(footprint.size()>=16) {
        mean/=float(footprint.size());
        double xx=0,zz=0,xz=0;
        for(auto p:footprint) {
            vec3 x=p-mean;
            xx+=x.x*x.x;zz+=x.z*x.z;xz+=x.x*x.z;
        }
        if(zz>xx*1.25)forward=glm::angleAxis(float(.5*std::atan2(2*xz,zz-xx)),Y)*Z;
        const vec3 side=glm::cross(Y,forward);
        vec2 lo{std::numeric_limits<float>::max()},hi=-lo;
        for(auto p:footprint) {
            vec2 v{glm::dot(p,side),glm::dot(p,forward)};
            lo=glm::min(lo,v); hi=glm::max(hi,v);
        }
        const auto mid=.5f*(lo+hi);
        center=side*mid.x+forward*mid.y+floorY*Y;
        leg.length=hi.y-lo.y;leg.width=hi.x-lo.x;
    }
    const auto inverse=glm::inverse(bind);
    leg.center=point(inverse,anchor+glm::conjugate(frame)*center);
    leg.forward=unit(mat3(inverse)*(glm::conjugate(frame)*forward),Z);
    leg.normal=unit(mat3(inverse)*Y,Y);
}

quat Character::Data::footOrientation(const Leg& leg) const {
    const mat3 shape(world[leg.ankle]);
    const vec3 normal=unit(shape*leg.normal,Y);
    const vec3 side=unit(glm::cross(normal,shape*leg.forward),perpendicular(normal));
    return glm::normalize(glm::quat_cast(mat3(side,normal,glm::cross(side,normal))));
}

void Character::Data::movePelvis(vec3 offset) {
    if(asset->pelvisJoint==none||glm::dot(offset,offset)<1.e-16f)return;
    const auto& n=asset->nodes[asset->pelvisJoint];
    for(int i=n.begin;i<n.end;++i)world[asset->order[i]][3]+=vec4(offset,0);
}

void Character::Data::lowerBody(const CharacterPose& p,quat frame) {
    root=p.feet;rootYaw=p.yaw;drop=0;
    std::array<Goal,2> goals{};
    std::array<FootControl,2> targets{p.rightFoot,p.leftFoot};
    if(!p.bindPose) {
        for(int side=0;side<2;++side) {
            const auto& leg=asset->legs[side];
            const vec3 displacement=side?p.leftFootOffset:p.rightFootOffset;
            if(!leg.available())continue;
            auto& f=targets[side];
            if(p.supportGround>0&&!f.authored&&!f.plant&&f.weight<=0) {
                // Sample FK before shifting the pelvis. Preserve the toe motion
                // and fade out automatic support during imported swing phases.
                const auto anchor=sole(leg);
                const float swing=glm::smoothstep(.001f*p.height,.016f*p.height,anchor.y-p.feet.y);
                f.position=anchor;
                f.rotation=footOrientation(leg);
                f.weight=f.rotationWeight=saturate(p.supportGround)*(1-swing);
            }
            if(glm::dot(displacement,displacement)<1.e-16f)continue;
            if(!f.plant&&f.weight<=0) {
                f.position=sole(leg);
                f.rotation=footOrientation(leg);
                f.weight=f.rotationWeight=1;
            }
            f.position+=displacement;
            if(f.plant&&displacement.y>.001f) {
                f.plant=false;
                f.weight=f.rotationWeight=1;
            }
        }
        movePelvis(frame*p.pelvisOffset);
    }
    const FootControl* controls[]={&targets[0],&targets[1]};
    for(int side=0;side<2;++side) {
        const auto& leg=asset->legs[side];
        if(!leg.available()) continue;
        const auto& c=*controls[side];
        auto& g=goals[side];
        g.weight=p.bindPose?0.f:(c.plant?1.f:saturate(c.weight));
        if(g.weight<=0)continue;
        const auto hip=joint(leg.hip),knee=joint(leg.knee),ankle=joint(leg.ankle);
        g.upper=glm::distance(hip,knee);g.lower=glm::distance(knee,ankle);
        if(std::min(g.upper,g.lower)<tolerance){g.weight=0;continue;}
        const quat current=footOrientation(leg);
        float r=c.plant?1.f:saturate(c.rotationWeight);
        g.rotation=r>0 ? glm::normalize(glm::slerp(current,glm::normalize(c.rotation),r)):current;
        g.target=c.position+(g.rotation*glm::conjugate(current))*(ankle-sole(leg));
        // Maintain a small bend at full extension to prevent an unstable
        // plane and knee snaps. Intersect the vertical reach limits of both
        // legs and smooth the change of active constraint in double support.
        g.reach=(g.upper+g.lower)*.998f;
        auto d=hip-g.target;
        const float reserved=(g.upper+g.lower)*.990f;
        float budget=std::sqrt(std::max(0.f,reserved*reserved-d.x*d.x-d.z*d.z));
        float allowance=(budget-d.y);
        float band=.018f*p.height;
        if(allowance<band)drop=lowerLimit(drop,allowance,band*g.weight)*g.weight+
                                   drop*(1-g.weight);
    }
    if(asset->pelvisJoint!=none) {
        drop=std::max(drop*saturate(p.pelvisCompensation),-p.maxPelvisDrop);
        movePelvis(Y*drop);
    }else drop=0;
    for(int side=0;side<2;++side) {
        const auto& leg=asset->legs[side];
        auto& result=state[side];
        if(!leg.available())continue;
        const auto& c=*controls[side];
        const auto& g=goals[side];
        if(g.weight>0) {
            const auto origin=joint(leg.hip);
            const vec3 delta=g.target-origin;
            const float minimum=std::abs(g.upper-g.lower)+std::min(g.upper,g.lower)*.001f;
            const float distance=std::clamp(glm::length(delta),minimum,std::max(minimum,g.reach));
            const float along=(distance*distance+g.upper*g.upper-g.lower*g.lower)/(2*distance);
            const float bend=std::sqrt(std::max(0.f,g.upper*g.upper-along*along));
            const auto ray=unit(delta,-Y);
            vec3 forward=unit(frame*Z+g.rotation*Z,frame*Z);
            const vec3 pole=unit(forward+float(leg.side)*.08f*(frame*X),frame*Z);
            const vec3 preferred=unit(c.kneeTarget-origin,pole);
            vec3 hint=unit(glm::mix(pole,preferred,saturate(c.kneeWeight)),pole);
            const vec3 lateral=frame*(X*float(leg.side));
            vec3 fallback=unit(lateral-ray*glm::dot(ray,lateral),perpendicular(ray));
            const vec3 normal=unit(hint-ray*glm::dot(hint,ray),fallback);
            const vec3 targetKnee=origin+ray*along+normal*bend;
            const vec3 targetAnkle=origin+ray*distance;
            rotate(leg.hip,align(joint(leg.knee)-origin,targetKnee-origin),g.weight);
            rotate(leg.knee,align(joint(leg.ankle)-joint(leg.knee),targetAnkle-targetKnee),g.weight);
            rotate(leg.ankle,g.rotation*glm::conjugate(footOrientation(leg)),g.weight);
            if(c.plant&&leg.toe!=none&&asset->nodes[leg.toe].parent==leg.ankle) {
                // Restore only the toe in a planted interval. Ignore imported
                // toe lift from a concurrent clip while the foot is on floor.
                mat4& previous=world[leg.toe];
                if(std::abs(glm::determinant(mat3(previous)))>1.e-14f) {
                    const auto correction=world[leg.ankle]*asset->nodes[leg.toe].rest.matrix()*glm::inverse(previous);
                    const auto& n=asset->nodes[leg.toe];
                    for(int j=n.begin;j<n.end;++j)world[asset->order[j]]=correction*world[asset->order[j]];
                }
            }
        }
        result={joint(leg.hip),joint(leg.knee),joint(leg.ankle),sole(leg),footOrientation(leg),true,
                c.plant&&g.weight>0,0};
        if(g.weight>0)result.targetError=glm::distance(result.sole,c.position);
    }
}
} // namespace studio
