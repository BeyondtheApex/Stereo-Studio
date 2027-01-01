#pragma once
#include "Scene.hpp"
#include "entities/Scene.hpp"
#include "character/Character.hpp"
#include "character/SurfaceFit.hpp"
#include "character/FingerFit.hpp"
#include <array>
#include <span>

namespace studio {
namespace wire { struct AnchorInput; struct DirectionInput; }
struct CastMember;
struct Sequence;
class Direction {
public:
    // The first six entries encode moving arm dependencies as index % 2.
    enum Point : uint8_t { RightHand,LeftHand,RightWrist,LeftWrist,RightElbow,LeftElbow,
        RightShoulder,LeftShoulder,RightSole,LeftSole,Root,Pelvis,Eyes,Rigid };
    enum Space : uint8_t { WorldSpace,ActorSpace,PalmSpace,BodySpace };
    struct Target {
        uint32_t index{}; // actor slot or index into the rigid binding table
        Point point{};
        Space space{};
        glm::vec3 offset{};
    };
    struct Marker {glm::vec3 p;glm::quat q;};
    struct Source {
        std::span<const CastMember> actors;
        const PhysicsState& state;
        const PhysicsRead& publication;
        uint32_t& bodyReads;
        const PhysicsBracket& interval;
    };
    Target parseTarget(const wire::AnchorInput&,const entities::Scene&);
    Marker sample(const Source&,const Target&);
    void depend(const Target&,double start,double end);
    void seal();
    bool needsHost(const Sequence&,uint64_t tick,double rate)const;
    std::span<const uint32_t> publishedBodies() const noexcept{return dynamicBodies;}
private:
    struct Body {
        uint32_t id{};
        bool fixed{},ready{};
        uint64_t world{},generation{},tick{};
        double sampleFraction=1;
        Marker pose{};
        glm::vec3 half{};
        float radius{};
    };
    std::vector<Body> bodies;
    std::vector<uint32_t> dynamicBodies;
    struct Window {double start{},end{};};
    std::vector<Window> windows;
    const Marker& pose(const Source&,uint32_t index);
    struct Span {
        double start{},end{},fadeIn{},fadeOut{};
        float weight=1;
        float influence(double t)const;
    };
    struct Frame : Span {
        std::optional<Target> pivot,second,focus,convergence;
        float mix=.5f;
    };
    struct Reach : Span {
        uint32_t arm{};
        Target target{};
        std::optional<glm::quat> rotation;
        float gap{},travel{},fingers{};
        uint32_t probe{};
    };
    struct Band {
        double start{};uint32_t offset{},count{};
        uint64_t deferred{},lower{};
    };
    uint64_t assisted{},deferred{},lower{};
    bool coupled(size_t i)const{return (assisted&(uint64_t(1)<<i))!=0;}
    double lastSample{};
    uint64_t driven{};
    std::vector<Reach> links;
    std::vector<HandProbe> probes;
    std::vector<FingerFit> digits;
    std::vector<Frame> cameras;
    std::vector<Band> bands;
    std::vector<uint16_t> order;
    void plan(size_t actors);
public:
    struct Constraint {
        float weight{};
        glm::vec3 target{},shift{};
    };
    std::vector<Constraint> constraints;
    void compile(const wire::DirectionInput& direction,const entities::Scene&,double duration,uint64_t assistedActors=0);
    void bindHands(std::span<const CastMember>,const std::array<uint64_t,2>& gripOwners={});
    bool fits(uint16_t id)const{return links[id].travel>0;}
    bool correct(std::span<const uint16_t>,const Character&,CharacterPose&,std::array<SurfaceFit,2>&,int pass,bool initial);
    bool fitDigits(std::span<const uint16_t>,const Character&,const Animation&,CharacterPose&,
                   std::array<SurfaceFit,2>&,const std::array<float,2>& weights)const;
    std::span<const uint16_t> schedule(double animation);
    bool affects(size_t slot)const{return !coupled(slot)&&(driven&(uint64_t(1)<<slot))!=0;}
    bool delayed(size_t i)const{return (deferred&(uint64_t(1)<<i))!=0;}
    bool sampleBase(size_t i)const{return ((deferred&~lower)&(uint64_t(1)<<i))==0;}
    uint32_t arm(uint16_t link)const{return links[link].arm;}
    bool apply(uint16_t link,double animation,const Source&,CharacterPose&,bool controlled);
    void frame(double animation,const Source&,Camera&,float& focus);
};
}
