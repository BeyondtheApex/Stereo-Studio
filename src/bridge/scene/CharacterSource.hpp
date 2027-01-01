#pragma once
#include "CharacterCast.hpp"
#include "renderer/Plan.hpp"
#include "runtime/animation/Publication.hpp"
#include <array>
#include <optional>

namespace studio::bridge {

// Cold sections and image shapes are independent of an animation sample.
// The caller can use the returned JSON as a literal CharacterLayout in TS.
std::string characterLayout(CastView);
// A source may delegate either complete motion stream to another owner.
// Internal buffers written by this same graph are always delegated.
struct MotionProviders {bool jointWorld{},shapeWeights{};};
// Active producer indices, validated against this exact dispatch and cast.
// This performs no device allocation.
std::vector<uint32_t> characterPorts(const render::Plan&,std::string_view prefix,CastView,MotionProviders={});

struct CharacterPage {
    animation::Receipt pose;
    std::vector<render::Input> inputs;
};
struct CharacterMotion {
    animation::Receipt pose;
    // A page has at most three publications. No per-sample allocation.
    std::array<render::Input,3> rows{};
    size_t count{};
    std::span<render::Input> inputs(){return std::span(rows).first(count);}
};
struct CharacterTransfers {
    uint64_t staticBytes{},textureBytes{},stagingPeak{},submissions{};
    uint64_t frames{},blocked{},paletteBytes{},weightBytes{},uniformBytes{};
    uint64_t retainedStaticBytes{},retainedTextureBytes{};
};

// Optional host adapter for the public standard character graph. Each input
// pins its physical allocation. An occupied page is never overwritten or
// waited on. Keep the Device alive until all retained leases are retired.
class CharacterSource final {
public:
    // A replacement may keep byte-identical immutable ranges of a source on
    // this Device. Motion pages and animation generations are always new.
    CharacterSource(Device&,const render::Plan&,std::string_view prefix,CastView,uint32_t pages=3,
                    const CharacterSource* previous=nullptr,MotionProviders={});
    ~CharacterSource();
    CharacterSource(const CharacterSource&)=delete;
    CharacterSource& operator=(const CharacterSource&)=delete;
    // The static geometry and maps are immutable for this installation.
    // A persistent host copies their leases once. Each successive motion
    // sample publishes only controls, joint transforms and shape weights.
    bool needsAnimation()const;
    std::span<const render::Input> fixed()const;
    std::optional<CharacterMotion> motion(CastView,uint64_t displayVersion);
    // Convenience for hosts that consume one complete page at a time.
    std::optional<CharacterPage> sample(CastView,uint64_t displayVersion);
    CharacterTransfers costs()const;
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace studio::bridge
