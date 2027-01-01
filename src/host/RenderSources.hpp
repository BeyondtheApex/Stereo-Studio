#pragma once
#include "renderer/Session.hpp"
#include <iosfwd>
#include <vector>

namespace studio {
struct StereoView;
class PhysicsProvider;
namespace host {

// A host opts in explicitly. Sources are outside both IRs. A file player or
// a native embedder can serve exactly the same unlinked input ports.
struct SourceSchedule {
    double displayHz{},startSeconds{};
    bool xr{};
    const PhysicsProvider* solver{};
    // The loader may decode the files but must not construct objects whose
    // authority belongs to the playback thread.
    bool background{};
    bool watching{};
};
struct Publications {
    std::span<const render::HostValue> inputs{};
    std::span<const render::SceneValue> acceleration{};
};

class RenderSources {
public:
    virtual ~RenderSources()=default;
    // Cold declarations. The host matches them exactly against live inputs.
    // Named history seeds share the same namespace as "unit/port".
    std::vector<std::string> inputs;
    struct Scene {std::string unit,name;};
    std::vector<Scene> scenes;
    // Registered cold inputs cannot be overwritten by a metrics stream or
    // a renderer export. A solver is opt-in, also for native embeddings.
    std::vector<std::filesystem::path> dependencies;
    bool usesPhysics{};

    // Resources belong to the device and outlive the session. Reconnect on
    // installation and after every surface rebind, without resetting time.
    virtual void activate(Device&)=0;
    virtual void reconnect(const render::Connections&)=0;
    // Called once after successful acquisition. The spans stay valid until
    // the next call. In-flight allocations are pinned by their Input leases.
    virtual Publications sample(const render::Sample&,const StereoView* views)=0;
    // Optional diagnostics after the final retirement. No per-frame string
    // formatting and no requirement that a native producer expose counters.
    virtual void report(std::ostream&)const{}
};
class RenderBinding {
public:
    virtual ~RenderBinding()=default;
    // Also called for checkLaunch. Do not activate a device or a producer
    // here. Keep any required plans by value, never by borrowed reference.
    virtual std::unique_ptr<RenderSources> prepare(const render::Session::Prepared&,
                                                   const SourceSchedule&)const=0;
};
} // namespace host
} // namespace studio
