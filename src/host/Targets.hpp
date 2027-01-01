#pragma once
#include "gpu/OutputAdapter.hpp"
#include "renderer/Session.hpp"
#include <array>

namespace studio::host {
// An application resolves logical unit and output names at installation.
// The target, operations and presentation objects are owned by the caller.
struct Target {
    std::string unit;
    std::string output;
    OutputAdapter adapter;
};
class Targets final {
    struct Slot {
        Target route;
        render::Unit unit{};
        std::array<gpu::TimelinePoint,Frames> points{};
        AcquiredOutput image{};
        bool eligible=true,postponed{};
        uint32_t receipt=UINT32_MAX;
    };
    Device& device;
    std::vector<Slot> slots;
    std::vector<render::Presentation> acquired;
    bool changed{},holding{};
    uint32_t page{};
    void finish(bool report);
public:
    Targets(Device&,std::span<const Target>);
    ~Targets();
    Targets(const Targets&)=delete;
    // All probes run before any acquisition. An optional unavailable
    // endpoint never prevents the remaining units from advancing.
    bool probe();
    bool needsBinding()const{return changed;}
    render::Session::Prepared bind(const render::Session::Prepared&)const;
    void installed(render::Session&);
    bool acquire(uint32_t,const render::Sample&);
    std::span<render::Presentation> presentations();
    // A candidate borrows the same acquired images and binary semaphores.
    // Its keys stay private until the Renderer commits the new graph.
    class Rebind {
        Targets& targets;
        std::vector<render::Unit> units;
        std::vector<render::Presentation> images;
        bool ready{};
    public:
        explicit Rebind(Targets& owner):targets(owner){}
        Rebind(const Rebind&)=delete;
        std::span<render::Presentation> review(const render::Connections&);
        void apply()noexcept;
    };
    const PredictedViews* projections()const;
    bool optional(render::Unit)const;
    // Call on both success and failure. The individual receipt decides
    // whether to present or abandon each acquired image.
    void finish(){finish(true);}
};
}
