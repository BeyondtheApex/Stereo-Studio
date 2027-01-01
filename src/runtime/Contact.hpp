#pragma once
#include "Program.hpp"
#include "character/Animation.hpp"
#include "character/PressureProbe.hpp"

namespace studio {
// Only these fixed-step variables follow the simulation publication.
// Imported support sets and mutable IK remain on the presentation side.
struct ContactMemory {
    float grasp{};
    // Keep the last physical contact frame through finger extension. The
    // released body can move many centimetres in a single display frame.
    glm::vec3 anchorNormal{0,1,0};
    float separation=0,linger=0;
    uint32_t anchorId=noBody;
    bool sphereAnchor=false;
    void advance(const PhysicsState&,const PhysicsConfig&,const Physics*);
};

// A reduced set of contact samples from the skin.
// Contacts retain vertex indices and sampled pad trajectories in palm space.
// Skinning the complete mesh stays on GPU.
class ContactHand {
    ContactMemory memory;
    float curl=.5f,along=.021f,sphereOffset=.022f;
    std::vector<uint32_t> supports;
    std::vector<uint32_t> graspSupports,sleeveSupports;
    struct Corner {uint32_t vertex,first,count;};
    struct SupportBounds {uint32_t joint;glm::vec3 midpoint,extent;};
    struct SupportBlock {uint32_t first,last,begin,end;};
    std::vector<SupportBlock> blocks;
    std::vector<SupportBounds> bounds;
    void prepareBlocks(const Character&);
    bool overlaps(const SupportBlock&,const glm::mat4*,glm::vec3 center,float shell)const;
    std::vector<Corner> corners;
    std::vector<glm::uvec2> neighbors;
    void fitSurface(Character&,const Animation&,CharacterPose&,glm::vec3 center,float radius,bool held,bool directed) const;
    void separateForearm(const Character&);
    void clearSleeve(Character&,const Animation&,CharacterPose&,glm::vec3 center,float radius,float amount,float freedom=0) const;
    std::vector<uint8_t> handVertices;
    // A small palm-space support set at sampled joint angles. One table
    // per digit, built on import. The current wrist frame supplies the
    // sphere in local space, even when IK had to limit wrist flexion.
    static constexpr int intervals=24;
    struct SupportCurve {std::array<glm::vec3,intervals+1> point;};
    std::array<std::vector<SupportCurve>,5> pads;
    std::array<std::vector<uint32_t>,5> padRows;
    std::vector<glm::vec3> heel;
    void fitPads(Character&,CharacterPose&);
    FingerControls wrap(glm::vec3 center,glm::vec3 inward,float radius) const;
public:
    // Opt in after importing the hand and matching the physical prop.
    // The runtime does no pressure work until the caller requests it.
    static void preparePressure(PressureProbe&,const Character&,const PhysicsConfig&);
    PressureResult pressure(const Character&,PressureProbe&,const PhysicsState&,const PhysicsConfig&,
                            bool directed=false,float strength=1,float preload=.00138f)const;
    void calibrate(Character&,const PhysicsConfig&);
    bool belongsToHand(size_t i)const{return i<handVertices.size()&&handVertices[i];}
    void reset(){memory={};}
    void accept(const ContactMemory& v)noexcept{memory=v;}
    void advance(const PhysicsState& s,const PhysicsConfig& cfg,const Physics* solver){memory.advance(s,cfg,solver);}
    // Null provider allows independent replay of the built-in prop and static surfaces.
    void solve(Character&,const Animation&,Evaluation&,const PhysicsState&,const PhysicsSample*,bool orient,
               const PhysicsBracket* interval=nullptr,uint32_t* reads=nullptr);
};
} // namespace studio
