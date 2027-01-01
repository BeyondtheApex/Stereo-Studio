#pragma once

#include "assets/Inputs.hpp"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace studio {
namespace rig { struct Binding; }
class Animation;

// Vulkan storage layout: six 16-byte slots per vertex. Blend skinMatrices()
// by weights before transforming. Matrices are column-major and include world.
// normal.xyz is unit length. normal.w stores right (+) or left (-) wrist
// and digit influence for rendering and triangle selection, zero elsewhere.
struct alignas(16) CharacterVertex {
    glm::vec4 position{0,0,0,1}, normal{0,1,0,0}, tangent{1,0,0,1}, uv{};
    glm::uvec4 joints{};
    glm::vec4 weights{1,0,0,0};
};
static_assert(sizeof(CharacterVertex) == 96);

// Sparse alternate skin. uv.w stores its signed 1-based index. Positive
// selects the right arm, negative the left, and zero the original skin only.
// Both the index and joint slots are relative to the owning actor.
struct alignas(16) CharacterSkinOverride {
    glm::uvec4 joints{};
    glm::vec4 weights{};
};
static_assert(sizeof(CharacterSkinOverride)==32);

struct alignas(16) CharacterDelta {
    glm::vec4 position{}; // bind-space delta, w = exact float index into morphWeights
    glm::vec4 normal{};   // xyz normal delta, w material occlusion delta
};
static_assert(sizeof(CharacterDelta)==32&&sizeof(glm::uvec2)==8);

struct CharacterPrimitive {
    uint32_t firstIndex{}, indexCount{}, material{};
};
struct CharacterTexture {
    std::string name;
    std::vector<uint8_t> bytes; // original PNG/JPEG, suitable for stbi_load_from_memory
    assets::Digest encodedDigest{};
};
struct CharacterMaterial {
    enum class AlphaMode : uint8_t { Opaque, Mask, Blend };
    std::string name;
    glm::vec4 baseColor{1}; // linear multiplier for the sRGB base-color texture
    float roughness{1}, metallic{0}, alphaCutoff{0.5f}, normalScale{1};
    int baseColorTexture{-1}, normalTexture{-1}, metallicRoughnessTexture{-1};
    AlphaMode alphaMode{AlphaMode::Opaque};
    bool doubleSided{};
    enum class Kind : uint8_t { Surface, Nail };
    Kind kind{Kind::Surface};             // explicit tag, independent of user material names
};
struct CharacterClip {
    std::string name;
    float duration{};
};
struct FootControl {
    glm::vec3 position{};                  // requested sole center in world metres
    glm::quat rotation{1,0,0,0};           // +Y sole normal, +Z towards toes
    float weight{},rotationWeight{1};      // blend position and orientation
    glm::vec3 kneeTarget{};                // optional world pole for the knee
    float kneeWeight{};
    bool plant{};                          // pin supplied world anchor and toe
    bool authored{};                       // preserve authored release even at zero influence
};
enum class LimbSection { UpperLeg,LowerLeg,WholeLeg,Foot,UpperArm,Forearm,Hand };
struct LegPose {
    glm::vec3 hip{},knee{},ankle{},sole{};
    glm::quat rotation{1,0,0,0};
    bool available{},planted{};
    float targetError{};                   // actual sole to requested anchor
};
struct CharacterImportOptions {
    bool refineUnarticulatedHands{true};
    bool loadExpressionProfile{true};      // optional sibling .face.json
    bool stabilizeFootwear{true};          // suppress shin influence on shoe soles
    bool stabilizeWaist{true};             // probe and correct severe bilateral hip compression
    bool stabilizeSleeves{true};           // arm-to-torso leaks across disconnected cloth surfaces
    bool refineThumbOpposition{true};      // derive thumb support on suitable wrist-only scan rigs
    bool refineHandDetail{false};          // optional close-up detail on calibrated, wrist-only scans
    bool stabilizeHandSkin{false};         // smooth inferred skin transitions without adding geometry
    bool operator==(const CharacterImportOptions&) const=default;
};
using FingerControls=std::array<float,5>; // thumb, index, middle, ring, little
struct ThumbPose {
    glm::quat rotation{1,0,0,0};           // palm-local swing from the open thumb
    float weight{};                       // independent thumb tracks have precedence
    float flexion{};                      // distal bend on a derived thumb [0,1.15] radians
};
// Shared upper-body response to both world-space palm targets. Angles
// are maximum additional rotations in radians. Reserve is in metres.
struct ReachAssist {
    float weight{};
    float reserve{.032f};
    float softness{.008f};
    float bend{.44f};
    float turn{.50f};
    float shoulder{.28f};
};
struct ReachAdjustment {
    glm::vec3 torso{};                    // facing-frame axis angle
    std::array<glm::vec3,2> shoulders{};   // right, left clavicle corrections
};

// Distance from the solved shoulder to a palm target, in world metres.
// Saturation is geometric. The residual can also reflect blending or softness.
struct PalmReach {
    float minimum{},maximum{},distance{},error{};
    bool saturated() const {return distance<minimum||distance>maximum;}
};

struct CharacterPose {
    float time{};                          // seconds, sampled absolutely
    glm::vec3 feet{};                      // center between the feet on floor
    float yaw{};                           // radians about +Y. Zero faces +Z
    float height{1.72f};                   // meters
    glm::vec3 rightTarget{}, leftTarget{}; // palm centers in world space
    float rightWeight{}, leftWeight{};     // IK blend [0,1]
    float rightGrip{}, leftGrip{};         // finger curl [0,1]
    int clip{-1}, blendClip{-1};           // -1 for natural idle
    float clipBlend{};
    float playbackSpeed{1.0f};
    bool loop{true};
    bool bindPose{};                       // ignore clips, rest shaping and IK
    glm::vec3 lookTarget{};
    float lookWeight{};
    // Optional independent hand orientation control. Palm frame in world
    // space: local +Y follows the fingers, +Z points out of the palm.
    glm::quat rightRotation{1,0,0,0}, leftRotation{1,0,0,0};
    float rightRotationWeight{}, leftRotationWeight{};
    FootControl rightFoot{},leftFoot{};
    glm::vec3 pelvisOffset{};              // metres in the facing frame
    float pelvisCompensation{1};           // downward reach correction in [0,1]
    float maxPelvisDrop{.18f};             // metres
    glm::vec3 rightElbowTarget{},leftElbowTarget{}; // optional world poles
    float rightElbowWeight{},leftElbowWeight{};
    glm::vec3 torsoRotation{};             // actor-frame axis-angle vector, radians
    glm::vec3 rightFootOffset{},leftFootOffset{}; // world offsets after sampling
    FingerControls rightFingers{-1,-1,-1,-1,-1},leftFingers{-1,-1,-1,-1,-1}; // negative uses grip
    std::span<const float> morphValues{};   // optional complete per-sample override
    bool trackEyes{};                     // absolute world gaze instead of legacy additive head turn
    ThumbPose rightThumb{},leftThumb{};
    float supportGround{};                 // automatic stance stabilization weight
    std::optional<float> rightElbowArc{},leftElbowArc{}; // signed unwrapped pole angle hints, radians
    float rightElbowOffset{},leftElbowOffset{}; // constraint correction about the reach axis, radians
    ReachAssist reach;
    // Blend the reference of the reaching arm from overhand to neutral
    // before applying the requested wrist orientation.
    float rightSupination{},leftSupination{};
};

struct CharacterAsset;
class Character {
public:
    // A lease pins immutable imported CPU data. Construct a new per-actor
    // pose and sampler identity before changing any animation state.
    using Imported=std::shared_ptr<const CharacterAsset>;
    Imported imported() const;
    static const assets::Inputs& dependencies(const Imported&);
    static Character instantiate(Imported);
    Character();
    ~Character();
    Character(Character&&) noexcept;
    Character& operator=(Character&&) noexcept;
    Character(const Character&) = delete;
    Character& operator=(const Character&) = delete;

    // Transactional import. Throws std::runtime_error on invalid/unsupported data.
    void load(const std::filesystem::path& source);
    void load(const std::filesystem::path& source,CharacterImportOptions options);
    bool loaded() const noexcept;
    // Fresh default pose with shared immutable asset. No file I/O, pose copy
    // or sampler state is inherited. Compile Animation per actor.
    Character instance() const;
    bool sharesAsset(const Character& other) const noexcept;
    void update(const CharacterPose& pose);

    const std::vector<CharacterVertex>& vertices() const;
    const std::vector<uint32_t>& indices() const;
    const std::vector<CharacterPrimitive>& primitives() const;
    const std::vector<CharacterMaterial>& materials() const;
    const std::vector<CharacterTexture>& textures() const;
    const std::vector<CharacterClip>& clips() const;
    const std::vector<glm::mat4>& skinMatrices() const;
    const std::vector<CharacterSkinOverride>& skinOverrides() const;
    glm::vec2 sleeveBlend() const;           // x right, y left
    glm::mat4 skinMatrix(size_t vertex) const; // single vertex CPU reference
    // Build an actor-relative triangle list on demand for contact queries.
    std::vector<glm::uvec3> handTriangles(bool left) const;
    std::vector<glm::uvec3> sectionTriangles(LimbSection part,bool left) const;
    glm::vec3 surfacePoint(uint32_t vertex) const; // after sparse morphs and skinning
    size_t oppositionSlots(bool left) const; // zero when no extra thumb control was derived
    int handDigit(uint32_t vertex,bool left) const; // dominant digit 0..4, -1 for palm or other
    // Sparse morph rows are immutable per loaded asset. Only weights change.
    const std::vector<glm::uvec2>& morphRanges() const; // {first, count} per vertex
    const std::vector<CharacterDelta>& morphDeltas() const;
    const std::vector<float>& morphWeights() const;
    const std::vector<std::string>& morphNames() const;
    // Opt in before the full pose sample. Each redirect starts from its
    // pre-IK arm and reads only target/weight/rotation/rotationWeight/supination.
    // Returns false if this pose or rig needs a full update instead.
    void cacheArms(bool enabled);
    bool redirectArm(bool left,const CharacterPose& endpoint);
    glm::vec3 rightHand() const;
    glm::vec3 leftHand() const;
    glm::quat rightPalmRotation() const;
    glm::quat leftPalmRotation() const;
    glm::vec3 rightShoulder() const;
    glm::vec3 leftShoulder() const;
    glm::vec3 rightElbow() const;
    glm::vec3 leftElbow() const;
    glm::vec3 rightWrist() const;
    glm::vec3 leftWrist() const;
    bool rightArmAvailable() const;
    bool leftArmAvailable() const;
    glm::vec3 eyeCenter() const;           // midpoint of the calibrated eye landmarks in world space
    glm::vec3 headDirection() const;       // forward axis of the animated head in world space
    glm::vec3 gazeDirection() const;       // visual estimate including calibrated eye controls
    bool trackGaze(glm::vec3 worldTarget,float weight=1.f); // re-solves from this sample, without IK
    LegPose rightLeg() const;
    LegPose leftLeg() const;
    glm::vec3 root() const;                // instance origin after authored motion
    float rootYaw() const;
    const ReachAdjustment& reachAdjustment() const;
    std::optional<PalmReach> palmReach(bool left,glm::vec3 worldTarget) const;
    glm::vec3 pelvis() const;
    float pelvisCorrection() const;        // final signed vertical shift

private:
    friend class Animation;
    friend class HandProbe;
    friend class FingerFit;
    void evaluate(const CharacterPose& pose,const rig::Binding* binding);
    struct Data;
    std::unique_ptr<Data> data_;
    const Data& data() const;
};
} // namespace studio
