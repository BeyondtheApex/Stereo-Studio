#pragma once
#include "Plan.hpp"
#include <functional>

namespace studio::core {class Document;}
namespace studio::render {
// Names are resolved at installation. Keys are local to this installation
// even when an equivalent program is retained by a successful replacement.
template<class Tag> struct SessionKey {
    uint64_t owner{};
    uint32_t index{};
    bool operator==(const SessionKey&)const=default;
};
using Unit=SessionKey<struct UnitTag>;
using Source=SessionKey<struct SourceTag>;
using Event=SessionKey<struct EventTag>;
// Borrowed, read-only resolver for one installation. Keep the keys, never
// this view, across replacement or after a staging callback returns.
class Connections {
    friend class Session;
    uint64_t owner_;
    std::span<const std::string> units_,events_,sources_;
    uint64_t previous_{};
    std::span<const uint32_t> retained_{};
    Connections(uint64_t id,std::span<const std::string> u,std::span<const std::string> e,
                std::span<const std::string> s):owner_(id),units_(u),events_(e),sources_(s){}
public:
    uint64_t installation()const{return owner_;}
    Unit unit(std::string_view)const;
    Event event(std::string_view)const;
    Source source(std::string_view)const;
    // A staged unit may retain its old executor, including event readbacks.
    // The old key is only valid until this installation succeeds.
    std::optional<Unit> retained(Unit)const;
};
struct Signal {
    Event event;
    uint64_t request{};
    // Exact links read this presentation sequence. Never substitute a
    // different version. Zero selects the sequence of the pulse.
    uint64_t exact{};
};
struct HostValue {
    Source source;
    Input input;
};
struct SceneValue {
    Unit unit;
    AccelerationInput scene;
};
struct BindingTarget {
    std::string_view unit;
    Surface surface;
};
struct Presentation {
    Unit unit;
    Destination destination;
    // Filled immediately after submission, even if a later pipeline fails.
    // Until then the host is responsible for abandoning the acquisition.
    std::optional<Receipt> accepted;
};
struct Pulse {
    Sample sample;
    std::span<const HostValue> sources{};
    std::span<const Signal> events{};
    bool display=true;
    // Host allowance for this pulse. Each progressive dispatch reserves its
    // declared slice. Actual GPU duration is measured separately.
    uint32_t budgetUs=UINT32_MAX;
    std::span<const SceneValue> acceleration{};
    std::span<Presentation> destinations{};
};
enum class Delivery {
    Idle, Submitted, Missing, Expired, NotReady, Busy, Deferred, Duplicate, Paused
};
struct Selection {
    uint32_t port{};
    uint64_t source{},generation{},version{},sequence{};
    bool initial{};
};
struct Decision {
    Delivery state{};
    Sample sample{};
    uint64_t request{},skipped{},rejected{};
    uint32_t iteration{};
    bool last{};
    std::optional<Receipt> receipt;
    std::span<const Selection> inputs{};
};
struct SessionCosts {
    uint64_t accepted{},skipped{},fallbacks{},expired{},busy{},deferred{},cancelled{},rejected{};
    Costs executor;
};

// One host pulse selects all historical inputs before any new writer reuses
// a slot. Current links then run in dependency order. Only a host explicitly
// submitting a new pulse advances time. Poll, read and publish never advance it.
class Session final {
    struct State;
    std::unique_ptr<State> state_;
public:
    // A device-independent package keeps the shader bytes and compiled
    // dependency order alive across a loading thread and the owner thread.
    class Prepared {
        friend class Session;
        struct Data;
        std::shared_ptr<const Data> data_;
        explicit Prepared(std::shared_ptr<const Data> p):data_(std::move(p)){}
    public:
        std::span<const std::string> units()const;
        std::span<const std::string> events()const;
        std::span<const std::string> sources()const;
        // Content identifiers of the modules actually used by the compiled
        // graph. Includes every unit, without duplicates.
        std::vector<std::string> shaderModules()const;
        const Plan& plan(uint32_t index)const;
        wire::RenderTrigger trigger(uint32_t index)const;
        // Minimum per-pulse allowance that admits each individual job.
        // Zero if the session has no progressive work.
        uint32_t minimumBudgetUs()const;
        RayRequirements rayRequirements()const;
        bool requiresAcceleration()const;
        gpu::ImageFeatures imageFeatures()const;
        gpu::ArithmeticFeatures arithmeticFeatures()const;
        gpu::MeshFeatures meshRequirements()const;
        bool requiresSampledImageIndexing()const;
        bool terminal(uint32_t unit,uint32_t output)const;
        // Bind only terminal display roots. This never changes the original
        // program. Replacing it later retains all unaffected unit histories.
        Prepared targets(std::span<const BindingTarget>)const;
    };
    static Prepared prepare(const std::filesystem::path&);
    static Prepared prepare(core::Document&&);
    static void check(const std::filesystem::path&);
    Session(Device&,const std::filesystem::path&,uint32_t cacheCapacity=256);
    Session(Device&,const Prepared&,uint32_t cacheCapacity=256);
    ~Session();
    Session(const Session&)=delete;
    Session& operator=(const Session&)=delete;
    // Build and validate a candidate before swapping. In-flight allocations
    // and externally retained images survive retirement of the old program.
    void replace(const std::filesystem::path&);
    void replace(const Prepared&);
    // Prepare GPU objects first, then let the host connect a complete set of
    // inputs for the next sample. Return nullopt to cancel. Spans must live
    // through stage(). No draw, clock advance or queue submission is made by
    // stage. On success submit that same sample with advance().
    using Review=std::function<std::optional<Pulse>(const Connections&)>;
    bool stage(const Prepared&,const Review&);
    Connections connections()const;
    Unit unit(std::string_view)const;
    Event event(std::string_view)const;
    std::span<const std::string> events()const;
    uint64_t installation()const;
    // Unlinked ports use "unit/port". A named initial value can be shared.
    Source source(std::string_view)const;
    const Plan& plan(Unit)const;
    std::span<const Decision> advance(const Pulse&);
    const Decision& decision(Unit)const;
    bool cancel(Unit,uint64_t request);
    void pause(Unit,bool);
    void invalidate(Unit);
    void resetHistory(Unit,std::string_view instance,std::string_view view={});
    void poll();
    bool ready(Unit,Receipt);
    std::optional<std::span<const std::byte>> read(Unit,Receipt,uint32_t output);
    Input publish(Unit,Receipt,uint32_t output,uint32_t port,Select=Select::Submitted)const;
    void enableTiming();
    std::optional<double> gpuMilliseconds(Unit,Receipt);
    uint32_t timedStepCount(Unit)const;
    bool stepMilliseconds(Unit,Receipt,std::span<double>);
    std::string inspection(Unit,Receipt)const;
    SessionCosts costs(Unit)const;
};
} // namespace studio::render
