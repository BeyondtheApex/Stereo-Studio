#pragma once
#include "File.hpp"
#include "contracts/generated/Outputs.hpp"
#include "core/Path.hpp"
#include "gpu/Device.hpp"
#include "renderer/Table.hpp"
#include <cmath>

namespace studio::runtime {class Host;}
namespace studio::host::bindings {

// Cold resolution. Publishers keep only integer slots on the hot path.
// Input handles are installed by the owner once per Session generation.
struct Registry {
    const render::Session::Prepared& program;
    const SourceSchedule& schedule;
    const std::filesystem::path root;
    RenderSources& sources;
    assets::WatchList* readerInputs{};
    size_t first{};

    const render::Plan& plan(std::string_view unit)const;
    std::filesystem::path asset(const std::filesystem::path& path);
    size_t slot(const std::string& unit,const std::string& port);
};

using Frame=std::span<render::HostValue>;
struct Costs {
    struct Tables {
        uint64_t uploads{},hits{},bytes{},compared{},ranges{},pages{};
        void add(render::TransferCost c){
            uploads+=c.publications;hits+=c.hits;bytes+=c.uploadedBytes;
            compared+=c.comparedBytes;ranges+=c.ranges;pages+=c.pages;
        }
    } recordings,columns,headsets,feedback;
    uint64_t ticks{},actorSamples{},geometryBytes{},mapBytes{},paletteBytes{},morphBytes{},uniformBytes{};
    struct Replacements {
        uint64_t installs{},samples{},geometry{},maps{},sharedGeometry{},sharedMaps{};
        void add(const Replacements& other){
            installs+=other.installs;samples+=other.samples;
            geometry+=other.geometry;maps+=other.maps;
            sharedGeometry+=other.sharedGeometry;sharedMaps+=other.sharedMaps;
        }
    } casts;
    uint64_t solves{},poses{},boundBytes{},leases{},surfaceBindings{},surfaceBytes{},feedbackBatches{},feedbackRows{};
    void write(std::ostream&)const;
};
class Stream {
public:
    virtual ~Stream()=default;
    virtual void activate(Device&)=0;
    // A changed reader can inspect the previous generation during activation.
    // Unlike borrowing an unchanged publisher this always creates new state.
    virtual void replace(Device& d,const Stream&){activate(d);}
    virtual void publish(Frame,const render::Sample&,const StereoView*)=0;
    virtual void measure(Costs&)const=0;
};
using Reader=std::unique_ptr<Stream>;

// Dense animation rows are in imported joint/channel order. An ECS row
// removal would silently change every following index.
inline constexpr std::string_view jointsLayout="skin-joint-world-v1",weightsLayout="skin-shape-weights-v1";
Reader cast(Registry&,const wire::RendererCast&,const wire::RendererBindings&);
struct RuntimeRows:Stream {
    virtual runtime::Host& host()=0;
};
using RuntimeReader=std::unique_ptr<RuntimeRows>;
RuntimeReader runtimeRows(Registry&,wire::RendererRuntime);
Reader physics(Registry&,std::shared_ptr<PhysicsProvider>,wire::RendererPhysics,RuntimeReader={});
inline uint64_t tickAt(double seconds,uint32_t hz){
    const auto index=std::floor(seconds*hz+1.e-8);
    ensure(index>=0&&index<double(UINT64_MAX),"Renderer input time out of range");
    return uint64_t(index);
}
} // namespace studio::host::bindings
