#include "Direction.hpp"
#include "Sequence.hpp"
#include "World.hpp"
#include "bridge/scene/SceneRenderer.hpp"
#include "contracts/Vector.hpp"
#include "contracts/generated/Outputs.hpp"
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace studio {
namespace {
static_assert(std::size(wire::LandmarkIdNames)==Direction::Rigid);
static_assert(unsigned(wire::LandmarkId::RightHand)==Direction::RightHand);
static_assert(unsigned(wire::LandmarkId::LeftHand)==Direction::LeftHand);
static_assert(unsigned(wire::LandmarkId::RightWrist)==Direction::RightWrist);
static_assert(unsigned(wire::LandmarkId::LeftWrist)==Direction::LeftWrist);
static_assert(unsigned(wire::LandmarkId::RightElbow)==Direction::RightElbow);
static_assert(unsigned(wire::LandmarkId::LeftElbow)==Direction::LeftElbow);
static_assert(unsigned(wire::LandmarkId::RightShoulder)==Direction::RightShoulder);
static_assert(unsigned(wire::LandmarkId::LeftShoulder)==Direction::LeftShoulder);
static_assert(unsigned(wire::LandmarkId::RightSole)==Direction::RightSole);
static_assert(unsigned(wire::LandmarkId::LeftSole)==Direction::LeftSole);
static_assert(unsigned(wire::LandmarkId::Root)==Direction::Root);
static_assert(unsigned(wire::LandmarkId::Pelvis)==Direction::Pelvis);
static_assert(unsigned(wire::LandmarkId::Eyes)==Direction::Eyes);
uint32_t actorIndex(const entities::Scene& scene,const std::string& name){
    const auto member=scene.member(scene.actor(name));
    ensure(bool(member),"Unknown actor in direction");
    return member->slot;
}
}
float Direction::Span::influence(double t)const {
    const double in=fadeIn>0?(t-start)/fadeIn:1;
    const double out=fadeOut>0?(end-t)/fadeOut:1;
    return weight*float(glm::smoothstep(0.,1.,std::min(in,out)));
}

Direction::Target Direction::parseTarget(const wire::AnchorInput& j,const entities::Scene& scene){
    Target a;
    if(j.body){
        ensure(!j.actor&&!j.point,"Unknown direction field on body target");
        const auto& name=*j.body;
        a.point=Rigid;
        if(j.space==wire::AnchorSpace::Body)a.space=BodySpace;
        else ensure(j.space==wire::AnchorSpace::World,"Invalid body space");
        const auto object=scene.object(name);
        ensure(bool(object),"Unknown direction body");
        const auto ref=scene.body(object);
        ensure(bool(ref),"Direction requires a physical body");
        const auto& physics=scene.layout().physics;
        Body body;
        body.id=ref->id;
        if(ref->source==entities::BodyBinding::Source::Prop)body.radius=physics.propRadius;
        else if(ref->source==entities::BodyBinding::Source::Hand)body.radius=physics.handRadius;
        else{
            const auto& entry=physics.bodies.at(ref->config);
            body.fixed=entry.mass==0;
            if(entry.shape==BodyShape::Sphere)body.radius=entry.radius;
            else body.half=entry.halfExtents;
            if(body.fixed){
                auto q=entry.rotation;
                body.pose={entry.position,{q.w,q.x,q.y,q.z}};
            }
        }
        auto slot=std::ranges::find(bodies,body.id,&Body::id);
        a.index=uint32_t(slot-bodies.begin());
        if(slot==bodies.end())bodies.push_back(body);
    }else{
        ensure(j.actor&&j.point,"Missing actor or direction landmark");
        a.index=actorIndex(scene,*j.actor);
        a.point=Point(*j.point);
        if(j.space==wire::AnchorSpace::Actor)a.space=ActorSpace;
        else if(j.space==wire::AnchorSpace::Palm&&a.point<=LeftWrist)a.space=PalmSpace;
        else ensure(j.space==wire::AnchorSpace::World,"Invalid landmark space");
    }
    if(j.offset)a.offset=vectorOf(*j.offset);
    return a;
}

void Direction::depend(const Target& a,double start,double end){
    if(a.point==Rigid&&!bodies[a.index].fixed)windows.push_back({start,end});
}

void Direction::seal(){
    dynamicBodies.clear();
    for(const auto& body:bodies)if(!body.fixed&&body.id!=propBody&&body.id!=noBody)
        dynamicBodies.push_back(body.id);
    std::ranges::sort(windows,{},&Window::start);
    size_t n=0;
    for(auto w:windows){
        if(n&&windows[n-1].end>=w.start)windows[n-1].end=std::max(windows[n-1].end,w.end);
        else windows[n++]=w;
    }
    windows.resize(n);
}

// One fixed tick may be shared by display frames, shutter samples and a
// retimed turn-around. Include every animation value before the next tick.
// A closed upper bound conservatively retains a pose at an exact cut.
bool Direction::needsHost(const Sequence& seq,uint64_t tick,double rate)const{
    if(windows.empty())return false;
    const double start=tick/rate-1.e-9,end=(tick+1)/rate;
    const auto [lo,hi]=seq.range(start,end);
    auto it=std::ranges::lower_bound(windows,lo,{},&Window::end);
    return it!=windows.end()&&it->start<=hi;
}

const Direction::Marker& Direction::pose(const Source& src,uint32_t index){
    auto& body=bodies[index];
    const auto& s=src.state;
    if(body.fixed)return body.pose;
    ensure(src.publication && s.output==PhysicsOutput::Interactive,"Missing published direction pose");
    const bool blend=src.interval.match==PhysicsMatch::Between;
    const auto fraction=blend?src.interval.alpha:1.;
    if(body.ready&&body.world==src.publication->world&&body.generation==s.generation&&
       body.tick==s.tick&&body.sampleFraction==fraction)return body.pose;
    auto update=[&](const auto& r){
        const auto q=r.rotation;
        body.pose={r.position,{q.w,q.x,q.y,q.z}};
    };
    if(body.id==propBody)update(s.prop);
    else if(body.id==noBody)update(s.hand);
    else{
        const auto r=blend?src.interval.bodyPose(body.id):src.publication->bodyPose(body.id);
        ensure(r.has_value(),"Direction body is unavailable");
        src.bodyReads+=blend?2u:1u;
        update(*r);
    }
    body.world=src.publication->world;
    body.sampleFraction=fraction;
    body.tick=s.tick;body.generation=s.generation;body.ready=true;
    return body.pose;
}

void Direction::compile(const wire::DirectionInput& d,const entities::Scene& scene,double duration,uint64_t assistedActors){
    ensure(scene.actorCount()>0&&scene.actorCount()<=64,"Invalid direction cast");
    *this={};lastSample=duration;assisted=assistedActors;
    auto span=[&](const auto& j,Span& s){
        s.start=j.start;s.end=j.end;s.fadeIn=j.fadeIn;s.fadeOut=j.fadeOut;s.weight=j.weight;
        ensure(s.start<s.end&&s.end<=duration&&s.fadeIn+s.fadeOut<=s.end-s.start+1.e-9,"Invalid direction interval");
    };
    if(d.reaches){
        links.reserve(d.reaches->size());
        for(const auto& j:*d.reaches){
            auto& r=links.emplace_back();
            span(j,r);
            r.arm=actorIndex(scene,j.actor)*2+(j.hand==wire::HandSide::Left);
            driven|=uint64_t(1)<<(r.arm/2);
            r.target=parseTarget(j.target,scene);
            depend(r.target,r.start,r.end);
            if(const auto& fit=j.surface){
                ensure(r.target.point==Rigid,"Surface fit requires a rigid body");
                r.fingers=fit->fingers;r.gap=fit->gap;r.travel=fit->travel;
            }
            if(j.rotation){
                const auto& q=*j.rotation;
                glm::dquat rot(q[3],q[0],q[1],q[2]);
                ensure(std::abs(glm::length(rot)-1)<.001,"Invalid relative orientation");
                r.rotation=glm::quat(glm::normalize(rot));
            }
        }
        if(!links.empty())plan(scene.actorCount());
    }
    if(d.framing){
        cameras.reserve(d.framing->size());
        double end=0;
        for(const auto& j:*d.framing){
            auto& f=cameras.emplace_back();
            span(j,f);
            ensure(f.start>=end,"Framing intervals must be ordered and disjoint");
            end=f.end;
            if(j.pivot)f.pivot=parseTarget(*j.pivot,scene);
            if(j.focus)f.focus=parseTarget(*j.focus,scene);
            if(j.convergence)f.convergence=parseTarget(*j.convergence,scene);
            ensure(f.pivot||f.focus||f.convergence,"Empty framing cue");
            if(j.second){
                ensure(bool(f.pivot),"Second landmark requires a pivot");
                f.second=parseTarget(*j.second,scene);
            }
            for(auto item:{&f.pivot,&f.second,&f.focus,&f.convergence})
                if(*item)depend(**item,f.start,f.end);
            if(j.mix){
                ensure(bool(f.second),"Mix requires a second landmark");
                f.mix=*j.mix;
            }
        }
    }
}

// A lead hand may change at an interval boundary. Plan each half-open band once
// at publication. No per-sample graph walk or prior-frame state is needed.
void Direction::plan(size_t actors){
    struct Event {double t;uint16_t link;bool begin;};
    std::vector<Event> times;
    times.reserve(links.size()*2);
    for(uint16_t i=0;i<links.size();++i){
        times.push_back({links[i].start,i,true});
        times.push_back({links[i].end,i,false});
    }
    std::ranges::sort(times,[](const auto& a,const auto& b){
        return a.t==b.t?a.begin<b.begin:a.t<b.t;
    });
    const auto arms=actors*2;
    constraints.resize(arms);
    std::array<int,128> active{};
    active.fill(-1);
    for(size_t first=0;first<times.size();){
        const auto t=times[first].t;
        // Interior boundaries are half-open. The final pose holds when a
        // clip ends so a camera or a linked hand never snaps back on pause.
        if(t==lastSample)break;
        do{
            const auto& e=times[first++];
            auto& i=active[links[e.link].arm];
            if(e.begin){
                ensure(i<0,"Overlapping reaches on the same hand");
                i=e.link;
            }else i=-1;
        }while(first<times.size()&&times[first].t==t);
        std::array<uint8_t,128> state{};
        Band batch{t,uint32_t(order.size())};
        // A shared spine couples both arms. Emit the pair as a contiguous
        // group after *all* prerequisites, including shoulders and eyes.
        auto visit=[&](auto&& self,uint32_t arm)->void{
            const bool pair=coupled(arm/2);
            const auto id=pair?arm&~1u:arm;
            const auto last=pair?id+1:id;
            if((active[id]<0&&active[last]<0)||state[id]==2)return;
            ensure(!state[id],"Cyclic reach targets");
            state[id]=1;
            if(pair)batch.deferred|=uint64_t(1)<<(id/2);
            for(auto j=id;j<=last;++j)if(active[j]>=0){
                const auto& a=links[active[j]].target;
                if(a.point==Rigid)continue;
                if(a.point<=LeftElbow)self(self,a.index*2+(a.point%2));
                else if(a.point<=LeftShoulder||a.point==Eyes){
                    if(coupled(a.index))self(self,a.index*2);
                }else batch.lower|=uint64_t(1)<<a.index;
            }
            state[id]=2;
            for(auto j=id;j<=last;++j)if(active[j]>=0)order.push_back(uint16_t(active[j]));
        };
        for(uint32_t i=0;i<arms;++i)visit(visit,i);
        batch.count=uint32_t(order.size())-batch.offset;
        bands.push_back(batch);
    }
}

std::span<const uint16_t> Direction::schedule(double t){
    deferred=lower=0;
    if(bands.empty())return {};
    std::ranges::fill(constraints,Constraint{});
    const auto end=std::ranges::upper_bound(bands,t,{},&Band::start);
    if(end==bands.begin())return {};
    deferred=end[-1].deferred;lower=end[-1].lower;
    return std::span<const uint16_t>(order).subspan(end[-1].offset,end[-1].count);
}

Direction::Marker Direction::sample(const Source& src,const Target& a){
    if(a.point==Rigid){
        auto m=pose(src,a.index);
        if(a.space!=BodySpace)m.q=glm::quat(1,0,0,0);
        m.p+=m.q*a.offset;
        return m;
    }
    const auto& c=*src.actors[a.index].character;
    Marker m{{},{1,0,0,0}};
    switch(a.point){
        case RightHand:m.p=c.rightHand();break;
        case LeftHand:m.p=c.leftHand();break;
        case RightWrist:m.p=c.rightWrist();break;
        case LeftWrist:m.p=c.leftWrist();break;
        case RightElbow:m.p=c.rightElbow();break;
        case LeftElbow:m.p=c.leftElbow();break;
        case RightShoulder:m.p=c.rightShoulder();break;
        case LeftShoulder:m.p=c.leftShoulder();break;
        case RightSole:m.p=c.rightLeg().sole;break;
        case LeftSole:m.p=c.leftLeg().sole;break;
        case Root:m.p=c.root();break;
        case Pelvis:m.p=c.pelvis();break;
        case Eyes:m.p=c.eyeCenter();break;
    }
    if(a.space==ActorSpace)m.q=glm::angleAxis(c.rootYaw(),glm::vec3(0,1,0));
    else if(a.space==PalmSpace)m.q=(a.point%2)?c.leftPalmRotation():c.rightPalmRotation();
    m.p+=m.q*a.offset;
    return m;
}

bool Direction::apply(uint16_t link,double t,const Source& src,CharacterPose& p,bool controlled){
    const auto& r=links[link];
    auto m=sample(src,r.target);
    const float w=controlled?-1.f:r.influence(t);
    constraints[r.arm]={w,m.p};
    if(w<=0)return false;
    const bool left=r.arm%2!=0;
    auto& strength=left?p.leftWeight:p.rightWeight;
    auto& target=left?p.leftTarget:p.rightTarget;
    // Existing IK receives (1-w)*strength. Preserve the remaining FK weight.
    strength=std::lerp(strength,1.f,w);
    target=glm::mix(target,m.p,w/strength);
    if(r.rotation){
        auto& weight=left?p.leftRotationWeight:p.rightRotationWeight;
        auto& rotation=left?p.leftRotation:p.rightRotation;
        weight=std::lerp(weight,1.f,w);
        rotation=glm::normalize(glm::slerp(rotation,m.q * *r.rotation,w/weight));
    }
    return true;
}

void Direction::bindHands(std::span<const CastMember> members,const std::array<uint64_t,2>& gripOwners){
    for(auto& r:links)if(r.travel>0){
        if(probes.empty())probes.resize(2*members.size());
        const auto& actor=members[r.arm/2];
        r.probe=2*actor.source+(r.arm%2);
        probes[r.probe].bind(*actor.character,r.arm%2!=0);
        ensure(probes[r.probe].triangleCount()>0,"Surface fit requires a skinned hand");
        // An authored zero is a deliberate open hand. Fold that choice into
        // the link at load time, keeping calibration out of unused roles.
        if(gripOwners[r.arm%2]&(uint64_t(1)<<(r.arm/2)))r.fingers=0;
        if(r.fingers>0){
            if(digits.empty())digits.resize(probes.size());
            digits[r.probe].bind(*actor.character,r.arm%2!=0);
        }
    }
}

bool Direction::fitDigits(std::span<const uint16_t> group,const Character& actor,const Animation& clips,
                          CharacterPose& request,std::array<SurfaceFit,2>& work,const std::array<float,2>& weights)const{
    if(digits.empty())return false;
    bool changed=false;
    for(auto id:group){
        const auto& r=links[id];
        const float amount=r.fingers*constraints[r.arm].weight*weights[r.arm%2];
        if(amount<=0)continue;
        const auto& body=bodies[r.target.index];
        const ContactObject shape{body.pose.p,body.half,body.pose.q,body.radius};
        // During approach/release the wrist intentionally leaves the surface.
        // Only this extra separation should relax the digits. The artist's
        // clearance is part of the intended contact.
        const float excess=std::max(0.f,work[r.arm%2].desired-r.gap);
        if(!digits[r.probe].apply(actor,clips,request,shape,amount,false,excess))continue;
        work[r.arm%2].retighten();
        changed=true;
    }
    return changed;
}

bool Direction::correct(std::span<const uint16_t> group,const Character& actor,CharacterPose& request,
                        std::array<SurfaceFit,2>& work,int pass,bool initial){
    bool changed=false;
    for(auto id:group){
        const auto& r=links[id];
        auto& c=constraints[r.arm];
        if(!r.travel||c.weight<=0)continue;
        const bool left=r.arm%2!=0;
        auto& fit=work[left];
        auto& target=left?request.leftTarget:request.rightTarget;
        const auto& body=bodies[r.target.index];
        const auto& [p,q]=body.pose; // apply() has resolved this tick's pose
        const auto& probe=probes[r.probe];
        const auto hit=body.radius>0?probe.sphere(actor,p,body.radius):probe.box(actor,p,body.half,q);
        if(!std::isfinite(hit.gap))continue;
        if(initial&&pass==0)fit.begin({p,body.half,q,body.radius},left?actor.leftHand():actor.rightHand(),
            left?actor.leftPalmRotation():actor.rightPalmRotation(),target,hit.gap,r.gap,r.travel,c.weight);
        if(!fit.update(hit,pass))continue;
        target=fit.target();
        c.shift=fit.shift;
        changed=true;
    }
    return changed;
}

void Direction::frame(double t,const Source& src,Camera& camera,float& focus){
    if(cameras.empty())return;
    auto end=std::ranges::upper_bound(cameras,t,{},&Frame::start);
    if(end==cameras.begin()||(t>=end[-1].end&&end[-1].end!=lastSample))return;
    const auto& f=end[-1];
    const float w=f.influence(t);
    if(w<=0)return;
    if(f.pivot){
        auto point=sample(src,*f.pivot).p;
        if(f.second)point=glm::mix(point,sample(src,*f.second).p,f.mix);
        camera.pivot=glm::mix(camera.pivot,point,w);
    }
    const auto eye=camera.eye();
    const auto axis=glm::normalize(camera.pivot-eye);
    auto depth=[&](const Target& target){return glm::dot(sample(src,target).p-eye,axis);};
    if(f.focus)focus=std::lerp(focus,std::clamp(depth(*f.focus),.05f,100.f),w);
    if(f.convergence)camera.convergence=std::lerp(camera.convergence,std::clamp(depth(*f.convergence),.15f,50.f),w);
}
}
