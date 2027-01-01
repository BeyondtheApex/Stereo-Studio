#pragma once
#include "runtime/Scene.hpp"
#include "contracts/generated/Properties.hpp"
#include "character/Character.hpp"
#include <cstddef>
#include <memory>
#include <string_view>
#include <array>
#include <span>
#include <filesystem>
namespace studio {
namespace core {class Document;}
class StudioSource;
struct ShaderInterface;
namespace wire {struct BehaviorPlan;struct CastInput;struct PropertyTrackInput;struct SkeletonInput;struct SequenceInput;struct RuntimePlan;struct OutputPlan;struct ComputePlan;}
// Immutable native IR data. No source evaluation or name lookup on the frame path.
struct EventState {
    float pulse{};
    int style=-1;
    float exposureOffset{};
    bool capture{};
};
struct Evaluation {
    Scene scene;
    GraphPlan graph;
    CharacterPose pose;
    std::array<float,2> fingerFit{1.f,1.f};
    bool rightCurl{},customLook{},leftHold{},rightOrient{};
};
// Logical property IDs and actor names have already been resolved. A
// dormant lane falls through to the track or to its unanimated stage value.
struct PropertyOverride {
    contract::Slot slot{contract::Slot::None};
    glm::vec4 value{},fallback{};
    bool enabled{},restore{};
};
using Overrides=std::span<const PropertyOverride>;
class Program {
public:
    struct Data;
    static constexpr std::size_t maxSourceBytes=32u*1024*1024-1;
    static Program read(core::Document&&);
    static Program read(const fs::path&);
    // No file access. The source path anchors subsequent resource resolution.
    static Program decode(const fs::path&,std::string_view source);
    // The catalog does not keep a displaced document alive. Only exact
    // watched source revisions without file-backed plans may be reused.
    class Snapshot {
        friend class Program;
        std::weak_ptr<Data> state;
        explicit Snapshot(const std::shared_ptr<Data>& d):state(d){}
    public:
        Snapshot()=default;
    };
    Snapshot snapshot()const noexcept{return Snapshot(data);}
    static Program reload(const fs::path&,std::string_view,const Snapshot&,bool& reused);
    static Program role(std::span<const wire::PropertyTrackInput>,double duration);
    void sampleRole(float seconds,Evaluation&,Overrides={})const;
    void prepare(float seconds,Evaluation&)const;
    void finish(Evaluation&,Overrides)const noexcept;
    Program();
    // Retain a read handle across a renderer-only program replacement.
    // No graph, track or document copy and no per-step retain.
    Program retain()const noexcept {return Program(data);}
    bool sameStage(const Program&)const;
    bool sameRuntime(const Program&)const;
    bool sameSource(const Program&)const;
    bool hasPresentation()const noexcept;
    bool hasReactions()const noexcept;
    const wire::BehaviorPlan* behaviors()const noexcept;
    const ShaderInterface& shaderInterface()const noexcept;
    double declaredDuration()const noexcept;
    const wire::SkeletonInput* skeletonInput()const noexcept;
    const wire::CastInput* castInput()const noexcept;
    const wire::SequenceInput* sequenceInput()const noexcept;
    const wire::RuntimePlan* runtime()const noexcept;
    const wire::OutputPlan* outputs()const noexcept;
    const wire::ComputePlan* compute()const noexcept;
    ~Program();
    Program(Program&&) noexcept;
    Program& operator=(Program&&) noexcept;
    void init(Evaluation&)const;
    void evaluate(float seconds,Evaluation&)const;
    void react(const PhysicsState&,EventState&)const;
    // Cold setup only. Resolve a public ID without retaining any source JSON.
    bool targets(contract::PropertyId id) const noexcept;
    uint32_t trackCount()const;
    uint32_t keyCount()const;
    float duration()const;
    std::string summary()const;
    const std::string& shaderModule()const;
    void save(const fs::path& file)const;
private:
    friend class StudioSource;
    static Program compile(const fs::path&,StudioSource);
    const StudioSource& source()const;
    explicit Program(const std::shared_ptr<Data>& p)noexcept:data(p){}
    std::shared_ptr<Data> data;
};
}
