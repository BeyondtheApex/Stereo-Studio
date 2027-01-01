#include "BodySupport.hpp"
#include <glm/geometric.hpp>
#include <glm/common.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace studio {
namespace {
using glm::vec2;
using glm::vec3;
constexpr float gravity=9.81f;
constexpr float pi=std::numbers::pi_v<float>;

struct Facing {
    float c,s;
    explicit Facing(float angle):c(std::cos(angle)),s(std::sin(angle)) {}
    vec2 world(vec2 v) const {return {c*v.x+s*v.y,c*v.y-s*v.x};}
    vec3 world(vec3 v) const {return {c*v.x+s*v.z,v.y,c*v.z-s*v.x};}
    vec3 local(vec3 v) const {return {c*v.x-s*v.z,v.y,c*v.z+s*v.x};}
};

bool valid(vec3 v) {return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);}
vec2 xz(vec3 v) {return {v.x,v.z};}
vec3 flat(vec2 p) {return {p.x,0,p.y};}
float cross(vec2 a,vec2 b) {return a.x*b.y-a.y*b.x;}
float norm2(vec3 v) {return glm::dot(v,v);}
void cap(vec3& v,float maxLength) {
    const float d=norm2(v);
    if (d>maxLength*maxLength) v*=maxLength/std::sqrt(d);
}

// Closed-form damped translation or rotation for a constant acceleration
// over a fixed step. An impulse is applied once, before this propagation.
void elastic(vec3& x,vec3& v,vec3 a,float omega,float ratio,float dt) {
    const float damp=ratio*omega;
    const float delta=omega*omega-damp*damp;
    float c,s;
    if (std::abs(delta)<1.e-5f) {
        c=std::exp(-damp*dt);
        s=c*dt;
    } else if (delta>0) {
        const auto f=std::sqrt(delta);
        const auto decay=std::exp(-damp*dt);
        c=decay*std::cos(f*dt);
        s=decay*std::sin(f*dt)/f;
    } else {
        const auto f=std::sqrt(-delta);
        const float p=std::exp((-damp+f)*dt),q=std::exp((-damp-f)*dt);
        c=.5f*(p+q);
        s=.5f*(p-q)/f;
    }
    const auto target=a/(omega*omega);
    const auto displacement=x-target;
    x=target+(c+damp*s)*displacement+s*v;
    v=(c-damp*s)*v-(omega*omega*s)*displacement;
}

struct Margin {
    float signedDistance{};
    vec2 excess{};
};

struct Domain {
    std::array<vec2,24> hull{};
    int count=0;
    float height=0;
    Domain(const SupportFoot& left,const SupportFoot& right,const SupportFoot& seat) {
        std::array<vec2,12> corners{};
        int size=0;
        vec3 center{};
        float total=0.f,feet=0.f;
        for (auto* f:{&left,&right,&seat}) {
            if (!std::isfinite(f->weight)) throw std::invalid_argument("Invalid support weight");
            const float w=std::clamp(f->weight,0.f,1.f);
            if (w<=0.f) continue;
            if (!valid(f->position) || !std::isfinite(f->yaw) ||
                !(f->halfExtents.x>0.f && f->halfExtents.y>0.f) ||
                !std::isfinite(f->halfExtents.x) || !std::isfinite(f->halfExtents.y))
                throw std::invalid_argument("Invalid support patch");
            center+=w*f->position;
            total+=w;
            if (f!=&seat) {height+=f->position.y*w; feet+=w;}
        }
        if (total==0.f) return;
        center/=total;
        height=feet ? glm::mix(height/feet,seat.weight>0.f ? seat.position.y : height/feet,
                               std::clamp(seat.weight,0.f,1.f)) : seat.position.y;
        for (auto* f:{&left,&right,&seat}) {
            const float w=std::clamp(f->weight,0.f,1.f);
            if (w<=0.f) continue;
            const Facing frame(f->yaw);
            // Retreat partial contacts towards the supported centre so a
            // foot losing weight cannot leave a full-sized phantom base.
            const vec2 middle=xz(center)+w*(xz(f->position)-xz(center));
            const vec2 radius=f->halfExtents*std::sqrt(w);
            for (float x:{-radius.x,radius.x}) for (float z:{-radius.y,radius.y})
                corners[size++]=middle+frame.world(vec2(x,z));
        }
        std::sort(corners.begin(),corners.begin()+size,[](vec2 a,vec2 b) {
            return a.x==b.x ? a.y<b.y : a.x<b.x;
        });
        auto append=[&](vec2 v,int floor) {
            while (count>=floor+2 && cross(hull[count-1]-hull[count-2],v-hull[count-1])<=0.f) --count;
            hull[count++]=v;
        };
        for (int i=0;i<size;++i) append(corners[i],0);
        const int lower=count-1;
        for (int i=size-2;i>=0;--i) append(corners[i],lower);
        if (count) --count;
    }
    Margin at(vec2 p) const {
        if (count<3) return {};
        float d2=std::numeric_limits<float>::max();
        vec2 nearest{};
        bool inside=true;
        for (int i=0;i<count;++i) {
            auto a=hull[i],edge=hull[(i+1)%count]-a;
            const auto length2=glm::dot(edge,edge);
            if (length2<=0.f) continue;
            if (cross(edge,p-a)<0.f) inside=false;
            const auto q=a+edge*std::clamp(glm::dot(p-a,edge)/length2,0.f,1.f);
            const auto distance=glm::dot(p-q,p-q);
            if (distance<d2) {d2=distance; nearest=q;}
        }
        return {std::sqrt(d2)*(inside ? 1.f : -1.f),inside ? vec2(0.f) : p-nearest};
    }
};

struct Wrench {
    vec3 force{},torque{},impulse{},angularImpulse{},inertia{};
    float mass{};
    bool applied=false;
    Wrench(const SupportInput& in,const Facing& facing) {
        mass=in.mass;
        const vec3 estimate=vec3(.050f,.014f,.046f)*(mass*in.height*in.height);
        for (int i=0;i<3;i++) inertia[i]=in.inertia[i]>0.f ? in.inertia[i] : estimate[i];
        for (const auto& load:in.loads) {
            if (!valid(load.point) || !valid(load.force) || !valid(load.impulse) || !valid(load.torque) ||
                load.carriedMass<0.f || !std::isfinite(load.carriedMass)) throw std::invalid_argument("Invalid body load");
            const vec3 arm=load.point-in.centerOfMass;
            const vec3 f=load.force-vec3(0,gravity*load.carriedMass,0);
            force+=f;
            torque+=load.torque+glm::cross(arm,f);
            impulse+=load.impulse;
            angularImpulse+=glm::cross(arm,load.impulse);
            if (load.carriedMass>0.f) {
                const vec3 r=facing.local(arm);
                inertia+=load.carriedMass*(vec3(norm2(r))-r*r);
                mass+=load.carriedMass;
            }
        }
        if (!valid(force) || !valid(torque) || !valid(impulse) || !valid(angularImpulse) ||
            !valid(inertia) || !std::isfinite(mass)) throw std::invalid_argument("Overflow in body load");
        applied=norm2(force)+norm2(torque)+norm2(impulse)+norm2(angularImpulse)>0.f;
    }
};
} // namespace

SupportOutput BodySupport::step(float dt,const SupportInput& in) {
    if (!active_ && in.loads.empty()) return {};
    if (!(dt>0.f && dt<=.1f) || !(in.height>0.f && in.mass>0.f) ||
        !std::isfinite(in.mass) || !std::isfinite(in.height) || !valid(in.centerOfMass) ||
        !valid(in.velocity) || !valid(in.inertia) || !std::isfinite(in.yaw) ||
        !(in.recoveryHz>0.f && in.recoveryHz<=40.f) ||
        !(in.dampingRatio>0.f && in.dampingRatio<=10.f) || !std::isfinite(in.weight))
        throw std::invalid_argument("Invalid support controller input");
    const float weight=std::clamp(in.weight,0.f,1.f);
    if (weight==0.f) {reset(); return {};}
    const Facing face(in.yaw);
    const Wrench w(in,face);
    if (!active_ && !w.applied) return {};
    SupportOutput out;
    const Domain base(in.left,in.right,in.seat);
    const float seated=std::clamp(in.seat.weight,0.f,1.f);
    const float pressure=in.mass*gravity-w.force.y;
    out.unsupported=base.count<3 || pressure<=0.f;
    speed_+=w.impulse/w.mass;
    spin_+=face.world(face.local(w.angularImpulse)/w.inertia);

    // XZ linear inverted pendulum capture point, with an external-wrench
    // pressure shift. A carried mass already contributes through torque and
    // pressure, so do not translate the input centre a second time.
    const float height=std::max(.10f*in.height,in.centerOfMass.y-base.height);
    const float tau=std::sqrt(height/gravity);
    const vec2 ordinary=xz(in.centerOfMass)+tau*xz(in.velocity);
    const vec2 pressureShift=out.unsupported ? vec2(0.f) :
        (height*xz(w.force)+vec2(-w.torque.z,w.torque.x))/std::max(pressure,.05f*in.mass*gravity);
    const vec2 perturbation=weight*(xz(offset_)+tau*xz(speed_)+pressureShift);
    const vec2 capture=ordinary+perturbation;
    out.capturePoint={capture.x,base.height,capture.y};
    auto margin=base.at(capture);
    out.balanceMargin=margin.signedDistance;

    // Motion and IK own their support transitions. An additive emergency
    // step may start only from two available, loaded feet. An intentional
    // step in the source clip alone cannot trigger this controller.
    const bool stableFeet=in.left.weight>=.65f && in.right.weight>=.65f;
    const bool canStep=!out.unsupported && in.allowStep && seated<.1f && stableFeet && weight>=.35f;
    if (!canStep || (stepping_ && !(left_ ? in.left : in.right).movable)) {
        stepping_=false;
        phase_=stepTime_=0.f;
    } else if (!stepping_ && margin.signedDistance<-.011f*in.height &&
               glm::length(perturbation)>.025f*in.height &&
               glm::dot(perturbation,margin.excess)>0.f && (in.left.movable || in.right.movable)) {
        const auto direction=glm::normalize(margin.excess);
        const float side=glm::dot(xz(in.left.position-in.right.position),direction);
        left_=in.left.movable && (!in.right.movable || side>=0.f);
        const float stride=std::clamp(-margin.signedDistance+.05f*in.height,.07f*in.height,.21f*in.height);
        recovery_=flat(direction*stride);
        stepping_=true;
        phase_=stepTime_=0.f;
    }
    vec3 foot{};
    if (stepping_) {
        const float travel=.19f+.32f*glm::length(recovery_);
        if (phase_<.5f) phase_=std::min(.5f,phase_+.5f*dt/travel);
        else if (phase_==.5f) {
            stepTime_+=dt;
            if (stepTime_>.16f && (margin.signedDistance>=0.f || glm::length(perturbation)<.012f*in.height))
                phase_+=.5f*dt/travel;
        } else phase_+=.5f*dt/travel;
        if (phase_>=1.f) {
            stepping_=false;
            phase_=stepTime_=0.f;
        } else {
            const float u=1.f-std::abs(2.f*phase_-1.f);
            foot=recovery_*(u*u*(3.f-2.f*u));
            foot.y=.036f*in.height*(16.f*u*u*(1.f-u)*(1.f-u));
            (left_ ? out.leftFootOffset : out.rightFootOffset)=weight*foot;
            SupportFoot moved=left_ ? in.left : in.right;
            moved.position+=weight*foot;
            moved.weight*=std::clamp(1.f-foot.y/.008f,0.f,1.f);
            const Domain actual(left_ ? moved : in.left,left_ ? in.right : moved,in.seat);
            out.balanceMargin=actual.at(capture).signedDistance;
        }
    }

    const float omega=2.f*pi*in.recoveryHz;
    elastic(offset_,speed_,w.force/w.mass,omega*(1.f+.55f*seated),in.dampingRatio,dt);
    elastic(rotation_,spin_,face.world(face.local(w.torque)/w.inertia),omega*.85f,in.dampingRatio,dt);
    cap(offset_,.11f*in.height);
    cap(rotation_,.48f);
    cap(speed_,2.5f*in.height);
    cap(spin_,7.f);
    active_=w.applied || stepping_ || norm2(offset_)+norm2(rotation_)>1.e-10f ||
            norm2(speed_)+norm2(spin_)>1.e-8f;
    if (!active_) {reset(); return {};}
    out.active=true;
    out.stepping=stepping_;
    out.stepLeft=stepping_ && left_;
    out.stepPhase=phase_;
    out.pelvisOffset=weight*face.local(offset_+.15f*flat(xz(foot)));
    out.torsoRotation=weight*face.local(rotation_);
    return out;
}

} // namespace studio
