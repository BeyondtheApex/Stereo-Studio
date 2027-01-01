#pragma once
#include "Internal.hpp"
#include <optional>
#include <unordered_map>

namespace studio::rig {
struct SourceSettings {
    std::string id;
    std::filesystem::path file;
    std::vector<std::pair<std::string,std::string>> joints;
    std::string root;
    std::optional<float> yaw,scale;
    using Translation=wire::MotionTranslation;
    Translation translation{};
    bool ozz{};
};
struct Destination {
    const std::vector<Node>& nodes;
    const std::array<Arm,2>& arms;
    const std::array<Leg,2>& legs;
    int pelvis;
    float facing;
};
struct Map {
    int target{none};
    quat pre{1,0,0,0},post{1,0,0,0};
    mat3 translation{1};
    Transform source,rest;
    bool translate{};
};
struct MotionSource {
    std::shared_ptr<const MotionSet> data;
    std::string id;
    std::vector<Map> joints;
    int root{none};
    float yaw{},scale{1};
    mat3 parent{1},inverseParent{1};
    quat parentRotation{1,0,0,0};
    bool ozz{};
};
struct ClipSampler {
    virtual ~ClipSampler()=default;
    virtual const Transform* sample(float ratio) const=0;
    virtual size_t bytes() const=0;
};
#if defined(STUDIO_CHARACTER_OZZ)
std::unique_ptr<ClipSampler> makeOzz(const std::shared_ptr<const MotionSet>& data,int index);
#endif
struct BoundClip {
    struct Channel { const Track* track{}; const Map* mapping{}; };
    std::shared_ptr<const MotionSource> source;
    std::vector<Channel> channels;
    std::vector<vec4> coverage; // translation, rotation, scale, morph weights
    const Track* rootTranslation{};
    const Track* rootRotation{};
    float start{},duration{};
};
// One immutable program per compilation. Binding identity follows the pose,
// including moves. Compressed tracks remain shared, mutable cursors do not.
struct Binding {
    const std::shared_ptr<const Program> program;
    const std::shared_ptr<const int> identity;
    Binding(std::shared_ptr<const Program>,std::shared_ptr<const int>);
    const ClipSampler* sampler(const Layer& layer) const noexcept {
        return cursors.empty()?nullptr:cursors[&layer-program->layers.data()].get();
    }
private:
    std::vector<std::unique_ptr<ClipSampler>> cursors;
};
std::shared_ptr<const MotionSource> mapMotion(const Destination&,const SourceSettings&);
void bindLayer(Layer&,const std::shared_ptr<const MotionSource>&,const std::vector<Node>&);
void sampleLayer(const Layer&,const ClipSampler*,float t,const std::vector<Node>&,std::vector<Transform>&);
inline float layerEnvelope(const Layer& l,float t) {
    const float a=l.fadeIn==0?1.f:saturate((t-l.start)/l.fadeIn);
    const float b=l.fadeOut==0?1.f:saturate((l.end-t)/l.fadeOut);
    return l.weight*std::min(a,b);
}
inline float layerWeight(const Layer& l,float t) {
    if(t<l.start||t>l.end||(!l.includeEnd&&t==l.end))return 0;
    return layerEnvelope(l,t);
}
void extractRootMotion(Program&);
void applyRootMotion(const Program&,CharacterPose&,float nativeHeight);
} // namespace studio::rig
