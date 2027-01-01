#pragma once
#include "Character.hpp"
#include "assets/Inputs.hpp"
#include "contracts/generated/Outputs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace studio::rig {
using glm::mat3;
using glm::mat4;
using glm::quat;
using glm::vec2;
using glm::vec3;
using glm::vec4;
constexpr vec3 X{1,0,0}, Y{0,1,0}, Z{0,0,1};
constexpr float tolerance=1.e-6f;
constexpr int none=-1;

[[noreturn]] inline void error(std::string message) {
    throw std::runtime_error("Character: "+message);
}
inline void check(bool ok, std::string_view message) {
    if (!ok) error(std::string(message));
}
inline bool finite(float v) { return std::isfinite(v); }
template<glm::length_t N>
inline bool finite(const glm::vec<N,float>& v) {
    for (int i=0;i<N;++i) if(!finite(v[i])) return false;
    return true;
}
inline bool finite(const mat4& v) {
    return finite(v[0]) && finite(v[1]) && finite(v[2]) && finite(v[3]);
}
inline vec3 unit(vec3 v, vec3 fallback) {
    const auto s=glm::dot(v,v);
    return s>tolerance*tolerance && finite(s) ? v*(1.0f/std::sqrt(s)) : fallback;
}
inline vec3 perpendicular(vec3 u) {
    return unit(glm::cross(u, std::abs(u.y)<0.9f ? Y : Z), X);
}
inline float saturate(float t) { return std::clamp(t,0.f,1.f); }
inline vec3 position(const mat4& m) { return vec3(m[3]); }
inline vec3 point(const mat4& m, vec3 p) { return vec3(m*vec4(p,1)); }
inline mat4 rotateAt(vec3 c,quat q) {
    mat4 m=glm::mat4_cast(q);
    m[3]=vec4(c-mat3(m)*c,1.f);
    return m;
}
struct Transform {
    vec3 pos{};
    quat rot{1,0,0,0};
    vec3 scale{1};
    mat4 matrix() const {
        mat4 m=glm::mat4_cast(rot);
        m[0]*=scale.x; m[1]*=scale.y; m[2]*=scale.z; m[3]=vec4(pos,1);
        return m;
    }
};
struct Node {
    std::string name;
    int parent{none};
    size_t firstShape{},shapeCount{};
    int begin{},end{}; // half-open subtree in DFS order
    Transform rest{};
    mat4 bind{1};
};
struct Slot {
    int node{};
    mat4 inverseBind{1};
};
struct ShapeEntry {
    uint32_t vertex{};
    vec4 position{},normal{};
    ShapeEntry(uint32_t index,CharacterDelta d) :vertex(index),position(d.position),normal(d.normal) {}
};
enum class Property { Position, Rotation, Scale, Weight };
enum class Curve { Linear, Step, Hermite };
struct Track {
    int node{};
    Property kind{};
    size_t shape{};
    Curve curve{};
    std::vector<float> time;
    std::vector<vec4> values;
    vec4 sample(float t) const;
};
struct Motion {
    float start{};
    std::vector<Track> tracks;
};
struct MotionSet {
    assets::Inputs inputs;
    std::vector<Node> nodes;
    std::vector<int> order;
    std::vector<CharacterClip> clips;
    std::vector<Motion> motions;
};
std::shared_ptr<const MotionSet> importMotionSet(const std::filesystem::path& source);
using Ease=wire::JointEase;
using RootMode=wire::ClipRootMode;
struct BoundClip;
struct Layer {
    std::shared_ptr<const BoundClip> imported;
    RootMode rootMode{};
    int clip{};
    float start{},end{},offset{},speed{},weight{},fadeIn{},fadeOut{};
    bool loop{},additive{},includeEnd{};
    std::vector<int> mask;
};
struct BoneTrack {
    struct Key { float t{}; quat value{1,0,0,0}; Ease ease{}; };
    int node{};
    bool additive{},actorSpace{};
    float weight{};
    std::vector<Key> keys;
};
struct ScalarTrack {
    struct Key { float t{},value{};Ease ease{}; };
    size_t channel{};
    bool additive{};
    float weight{1};
    std::vector<Key> keys;
};
struct RootKey {
    float t{};
    vec3 position{},pelvis{};
    float yaw{};
    Ease ease{};
};
struct FootKey {
    float t{};
    FootControl target;
    Ease ease{};
};
struct Locomotion {
    float referenceHeight{1.72f},compensation{1},maxDrop{.18f};
    std::vector<RootKey> root;
    std::array<std::vector<FootKey>,2> feet;
    bool active() const {return !root.empty()||!feet[0].empty()||!feet[1].empty();}
};
struct Program {
    std::weak_ptr<const CharacterAsset> asset;
    std::vector<Layer> layers;
    std::vector<RootKey> extracted;
    std::vector<BoneTrack> bones;
    std::vector<ScalarTrack> expressions,fingers;
    Locomotion locomotion;
};
struct Phalanx {
    int joint{};
    vec3 axis{};
    float angle{};
    int digit{};
};
struct Curl {
    size_t parent{};
    vec3 pivot{},axis{}; // hand-local segment pivot and axis
    float angle{};
    int digit{};
};
struct Leg {
    int side{};
    int hip{none},knee{none},ankle{none},toe{none};
    vec3 center{},forward{},normal{}; // ankle local
    float length{},width{};
    bool available() const {return hip!=none&&knee!=none&&ankle!=none;}
};
struct Arm {
    int side{};
    int upper{none}, lower{none}, hand{none}, clavicle{none};
    vec3 center{},normal{},thumb{}; // hand-local
    std::vector<Phalanx> fingers;
    size_t oppositionSlots{};
    vec3 thumbHinge{};
    bool available() const { return upper!=none && lower!=none && hand!=none; }
};
enum class ArmGoal { Rest, Palm, Wrist };
struct ElbowControl {
    vec3 target{};
    float weight{};
    std::optional<float> arc;
    float offset{};
};
} // namespace studio::rig

namespace studio {
// The builder is the only mutable owner. Publishing the base subobject as
// const releases all temporary import buffers and freezes every derived row.
struct CharacterAsset {
    assets::Inputs inputs;
    int handDigit(uint32_t index,bool left)const;
    std::vector<CharacterVertex> vertices;
    std::vector<CharacterSkinOverride> overrides;
    glm::vec2 sleeveLeak{};
    glm::uvec2 sleeveCount{};
    glm::vec3 sleeveUp{};
    std::vector<glm::uvec2> morphRanges;
    std::vector<CharacterDelta> deltas;
    std::vector<float> restWeights;
    size_t importedMorphs{};
    std::vector<std::string> morphNames;
    std::vector<uint32_t> indices;
    std::vector<CharacterPrimitive> primitives;
    std::vector<CharacterMaterial> materials;
    std::vector<CharacterTexture> textures;
    std::vector<CharacterClip> clips;
    std::vector<rig::Motion> motions;
    std::vector<rig::Node> nodes;
    std::vector<int> order;
    std::vector<rig::Slot> slots;
    struct Extra {int side; rig::Curl bend; int original{rig::none}; float influence{1},distal{};};
    std::vector<Extra> extra;
    struct Waist {
        struct Helper { uint32_t slot; int side; glm::vec4 plane; };
        glm::mat3 toPelvis{1};
        std::array<glm::vec3,2> up{};
        glm::vec3 chestUp{};
        float strength{};
        size_t tested{},folded{};
        std::vector<Helper> helpers;
    } waist;
    std::array<rig::Arm,2> arms;
    std::array<rig::Leg,2> legs;
    int pelvisJoint{rig::none};
    int spine{rig::none}, head{rig::none};
    struct ReachChain {
        int low{rig::none},high{rig::none};
        std::array<int,2> clavicle{rig::none,rig::none};
    } reachChain;
    float nativeHeight{1}, facing{};
    glm::vec3 anchor{};
    struct EyeCalibration {
        glm::vec3 bindEyes{},localEyes{};
        glm::mat3 headAxes{1},spineAxes{1};
        int channel[2]{rig::none,rig::none};
        bool calibrated{},torso{};
        size_t nodeCount{};
        std::vector<size_t> slots;
    } gaze;
};

struct CharacterBuilder final : CharacterAsset {
    CharacterImportOptions options{};
    std::vector<rig::ShapeEntry> shapeEntries;
    std::vector<glm::mat4> palette;
    std::filesystem::path expressionProfile;
    void import(const std::filesystem::path&);
    void prepare();
    void prepareMorphs();
    void loadExpressions();
    void prepareHand(rig::Arm& arm);
    void prepareOpposition(rig::Arm& arm);
    void prepareHandDetail();
    void prepareFoot(rig::Leg& leg);
    void prepareWaist();
    void prepareSleeves();
    void prepareHandCoverage();
    void prepareGaze();
    void prepareReach();
};

struct Character::Data {
    explicit Data(std::shared_ptr<const CharacterAsset>);
    const std::shared_ptr<const CharacterAsset> asset;
    const std::shared_ptr<const int> identity=std::make_shared<int>();
    std::vector<rig::Transform> local,mix;
    std::vector<glm::vec4> contributions;
    std::vector<glm::mat4> world,palette;
    std::vector<float> morphWeights,mixWeights;
    std::array<rig::ElbowControl,2> elbows;
    ReachAdjustment adjustment{};
    std::array<LegPose,2> state;
    glm::vec3 root{};
    glm::vec2 sleeve{};
    float rootYaw{},drop{};
    struct Gaze {
        glm::vec3 fallback{};
        glm::quat body{1,0,0,0};
        float weights[2]{};
        bool enabled{},mutableEyes{};
        std::vector<glm::mat4> original;
    } gaze;
    struct ArmCache {
        struct Limb {
            std::vector<glm::mat4> rest;
            std::vector<uint32_t> slots;
        };
        std::array<Limb,2> limbs;
        CharacterPose pose;
        glm::quat frame{1,0,0,0};
        bool ready{};
    };
    std::unique_ptr<ArmCache> armCache;
    void saveArmPose(const CharacterPose&,glm::quat frame);
    void finishArm(const rig::Arm&,const CharacterPose&,glm::quat frame);
    void updateDigits(const CharacterPose&,int side=-1);
    void updateSleeves(bool bindPose);
    void updateWaist();
    void recordGaze(const CharacterPose&);
    glm::vec3 eyeCenter() const;
    glm::vec3 gazeDirection() const;
    glm::quat headOrientation() const;
    bool trackGaze(glm::vec3,float);
    void evaluate(const CharacterPose&,const rig::Binding* binding=nullptr);
    void apply(const rig::Binding& binding,float time);
    void actorRotations(const rig::Program& program,float time,glm::quat frame);
    void sample(int clip,float t,bool loop,std::vector<rig::Transform>& output,std::vector<float>& weights) const;
    void rotate(int joint,glm::quat q,float influence=1);
    void lowerBody(const CharacterPose&,glm::quat frame);
    void assistReach(const CharacterPose&,glm::quat frame);
    glm::quat footOrientation(const rig::Leg& leg) const;
    glm::vec3 sole(const rig::Leg& leg) const {return rig::point(world[leg.ankle],leg.center);}
    void movePelvis(glm::vec3 offset);
    void solveArm(const rig::Arm&,glm::vec3 target,glm::quat frame,float influence,rig::ArmGoal goal=rig::ArmGoal::Palm,float softness=0,float supination=0);
    glm::quat orientation(const rig::Arm&) const;
    void orient(const rig::Arm&,glm::quat target,glm::quat frame,float weight,float reach);
    void grip(const rig::Arm&,float weight,const FingerControls& controls);
    glm::vec3 joint(int i) const {return i!=rig::none ? rig::position(world[i]):glm::vec3{};}
    glm::vec3 palm(const rig::Arm& a) const {return a.available() ? rig::point(world[a.hand],a.center):glm::vec3{};}
};
} // namespace studio
