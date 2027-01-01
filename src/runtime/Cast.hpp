#pragma once
#include "Sequence.hpp"
#include "Direction.hpp"
#include "Launch.hpp"
#include "bridge/scene/SceneRenderer.hpp"
#include "character/Animation.hpp"
#include "contracts/generated/Outputs.hpp"
#include <memory>
#include <numeric>

namespace studio {
// Slot zero is the lead with interactive controls. Other actors have independent
// skeletons, local time maps, curves and rig evaluation. No index lookup by name
// occurs in the frame loop.
struct Cast {
    // Vertex indices, material slots, probes and upload aliases all belong
    // to the imported variant. Two roles can use one GLB at different detail.
    using Asset=entities::Model;
    struct Role {
        Character character;
        Animation animation;
        Evaluation pose;
        Program tracks;
        AnimationClock clock;
        void sample(double t,bool base,Overrides edits={}){
            tracks.sampleRole(float(clock.animation(t)),pose,edits);
            if(base)animation.update(character,pose.pose);
        }
    };
    struct Attention {
        Direction::Target target;
        double start,end,fadeIn,fadeOut,transition{};
        float strength;
        float weight(double t)const{
            double a=fadeIn>0?(t-start)/fadeIn:1;
            double b=fadeOut>0?(end-t)/fadeOut:1;
            return strength*float(glm::smoothstep(0.,1.,std::min(a,b)));
        }
    };
    struct Gaze {
        std::vector<Attention> cues;
        float weight{};
        const Attention* active{};
        const Attention* previous{};
        float mix=1;
        glm::vec3 target{};
    };
    std::vector<Role> roles;
    std::vector<CastMember> members;
    std::vector<std::string> names;
    std::vector<Gaze> gazes;
    Direction direction;
    double lastSample{};
    template<class Acquire> void compile(const Program& program,const Character& lead,const Asset& leadAsset,
                 const Animation::Resolve& resolve,entities::Scene& scene,Acquire&& acquire){
        scene.bindActor("$lead",leadAsset);
        members.push_back({&lead,0});names.emplace_back("$lead");
        const auto* cast=program.castInput();
        if(!cast)return;
        // Keep member addresses stable until the whole vector moves into Session.
        roles.reserve(cast->roles.size());
        const double duration=lastSample=program.declaredDuration();
        for(const auto& entry:cast->roles){
            ensure(!scene.actor(entry.name),"Invalid or duplicate actor name");
            const auto asset=Animation::asset(&entry.skeleton);
            ensure(asset.has_value(),"A cast member needs a skeleton asset");
            auto& r=roles.emplace_back();
            const auto key=scene.bindActor(entry.name,resolve(utf8Path(*asset)),Animation::importOptions(&entry.skeleton));
            const auto [slot,source]=scene.member(key).value();
            r.character=source!=slot?members[source].character->instance():acquire(*scene.model(key));
            members.push_back({&r.character,source});names.push_back(entry.name);
            r.clock=AnimationClock::compile(entry.time,entry.duration,duration);
            r.tracks=Program::role(entry.tracks,entry.duration);
            r.animation.compile(&entry.skeleton,entry.duration,r.character,resolve);
        }
        if(cast->direction){
            uint64_t assisted=0;
            std::array<uint64_t,2> gripOwners{};
            auto mark=[&](const Program& tracks,uint32_t i){
                using Id=contract::PropertyId;
                const auto bit=uint64_t(1)<<i;
                if(tracks.targets(Id::ActorReachAssist))assisted|=bit;
                if(tracks.targets(Id::ActorRightGrip)||tracks.targets(Id::ActorGrip))gripOwners[0]|=bit;
                if(tracks.targets(Id::ActorLeftGrip)||tracks.targets(Id::ActorLeftGripHold))gripOwners[1]|=bit;
            };
            mark(program,0);
            for(uint32_t i=0;i<roles.size();++i)mark(roles[i].tracks,i+1);
            direction.compile(*cast->direction,scene,duration,assisted);
            direction.bindHands(members,gripOwners);
        }
        const auto& cues=cast->attention;
        // A silent cast can still have overlapping rigid reach/framing windows.
        // All windows must reach direction.seal() before the host queries them.
        if(!cues.empty())gazes.resize(members.size());
        auto resolveName=[&](const std::string& id){
            const auto member=scene.member(scene.actor(id));
            ensure(bool(member),"Unknown actor in attention link");
            return member->slot;
        };
        for(const auto& cue:cues){
            const uint32_t from=resolveName(cue.from);
            Attention a{};
            ensure(!cue.body||(!cue.to&&!cue.point),"Ambiguous gaze target");
            const wire::AnchorInput placement{cue.to,cue.body,cue.point,cue.space,cue.offset};
            a.target=direction.parseTarget(placement,scene);
            ensure(a.target.point==Direction::Rigid||from!=a.target.index,"An actor cannot track itself");
            a.start=cue.start;a.end=cue.end;
            a.fadeIn=cue.fadeIn;a.fadeOut=cue.fadeOut;
            a.strength=cue.weight;
            auto& out=gazes[from].cues;
            ensure(a.end<=duration&&a.end>a.start&&a.fadeIn+a.fadeOut<=a.end-a.start+1.e-9&&
                (out.empty()||a.start>=out.back().end),"Invalid or overlapping gaze intervals");
            if(cue.transition){
                a.transition=*cue.transition;
                ensure(a.transition>0&&!out.empty()&&out.back().end==a.start&&out.back().fadeOut==0&&
                    a.fadeIn==0&&a.transition+a.fadeOut<=a.end-a.start+1.e-9,"Invalid gaze transition");
            }
            direction.depend(a.target,a.start,a.end);
            if(a.transition>0)direction.depend(out.back().target,a.start,a.start+a.transition);
            out.push_back(a);
        }
        direction.seal();
    }
    // Only candidate-owned actors are changed during preparation.
    void selectArmCaches(Character& lead){
        for(size_t i=0;i<members.size();++i)
            (i?roles[i-1].character:lead).cacheArms(direction.affects(i));
    }
    void direct(std::span<const uint16_t> links,const Direction::Source& src,Character& lead,const Animation& motion,
                Evaluation& leadPose,double t,bool blockRight,bool blockLeft,auto&& finishLead){
        for(size_t k=0;k<links.size();){
            const auto first=direction.arm(links[k]);
            const auto i=first/2;
            const bool pair=direction.delayed(i);
            auto& controls=i?roles[i-1].pose:leadPose;
            auto& p=controls.pose;
            const size_t begin=k;
            bool changed=false,fit=false;
            do{
                const auto link=links[k++];
                const bool controlled=i==0&&(direction.arm(link)%2?blockLeft:blockRight);
                if(direction.apply(link,t,src,p,controlled)){
                    changed=true;
                    fit|=direction.fits(link);
                }
            }while(pair&&k<links.size()&&direction.arm(links[k])/2==i);
            // The contact solve and all arm pins must see the same trunk.
            // Even if both inputs took control there is still a pose to emit.
            if(!pair&&!changed)continue;
            Character& actor=i?roles[i-1].character:lead;
            auto sample=[&](bool refreshDigits=false){
                if(!refreshDigits&&!pair&&actor.redirectArm(first%2!=0,p))return;
                if(i)roles[i-1].animation.update(actor,p);
                else if(pair)finishLead();
                else motion.update(lead,p);
            };
            if(!fit){sample();continue;}
            // A physical right hand can adjust grip, thumb and wrist. Replay
            // its inputs on each trunk solve rather than accumulating offsets.
            auto request=p;
            std::array<SurfaceFit,2> work{};
            const auto group=links.subspan(begin,k-begin);
            auto settle=[&](bool initial){
                for(int pass=0;pass<SurfaceFit::maxSteps;++pass){
                    if(!direction.correct(group,actor,request,work,pass,initial))break;
                    p=request;
                    sample();
                }
            };
            sample();
            settle(true);
            const auto& clips=i?roles[i-1].animation:motion;
            if(direction.fitDigits(group,actor,clips,request,work,controls.fingerFit)){
                p=request;
                // Refresh the cached clip + finger pose once per actor.
                // Both hands then settle on the same trunk and original budgets.
                sample(true);
                settle(false);
            }
        }
    }
    void attention(const Direction::Source& src,Character& lead,double t){
        if(gazes.empty())return;
        // Snapshot all targets first. Mutual gaze and cycles have no order dependence
        // and don't sample stale transforms after seeks or a reverse time map.
        bool any=false;
        for(auto& g:gazes){
            g.weight=0;g.active=nullptr;g.previous=nullptr;
            auto next=std::ranges::upper_bound(g.cues,t,{},&Attention::start);
            if(next==g.cues.begin()||(t>=next[-1].end&&next[-1].end!=lastSample))continue;
            g.active=&next[-1];g.weight=g.active->weight(t);
            const double elapsed=t-g.active->start;
            if(elapsed<g.active->transition){
                g.previous=&next[-2];
                g.mix=float(glm::smoothstep(0.,g.active->transition,elapsed));
                g.weight=std::lerp(g.previous->strength,g.weight,g.mix);
            }
            any|=g.weight>0;
        }
        if(!any)return;
        int passes=1;
        for(auto& g:gazes)if(g.weight>0){
            if(g.previous){passes=5;break;}
            if(g.active->target.point==Direction::Eyes&&gazes[g.active->target.index].weight>0)passes=3;
        }
        // A rotating head moves the eye center. A bounded Jacobi iteration
        // refines mutual eye contact without carrying state across samples.
        for(int pass=0;pass<passes;++pass){
            for(size_t i=0;i<gazes.size();++i){
                auto& g=gazes[i];
                if(g.weight<=0)continue;
                g.target=direction.sample(src,g.active->target).p;
                if(!g.previous)continue;
                const auto start=direction.sample(src,g.previous->target).p;
                const auto eye=members[i].character->eyeCenter();
                const auto a=start-eye,b=g.target-eye;
                const float l=glm::length(a),r=glm::length(b);
                if(l<1.e-5f||r<1.e-5f){g.target=glm::mix(start,g.target,g.mix);continue;}
                // Interpolate angle and range independently. A near fingertip
                // should not get skipped on the way to a distant face.
                const auto q=glm::slerp(glm::quat(1,0,0,0),glm::quat(a/l,b/r),g.mix);
                g.target=eye+(q*(a/l))*std::lerp(l,r,g.mix);
            }
            for(size_t i=0;i<gazes.size();++i){
                const auto& g=gazes[i];
                if(g.weight>0)(i?roles[i-1].character:lead).trackGaze(g.target,g.weight);
            }
        }
    }
};
} // namespace studio
