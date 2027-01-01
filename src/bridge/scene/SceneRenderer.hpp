#pragma once
#include "gpu/OutputAdapter.hpp"
#include <initializer_list>
#include "gpu/graph/OutputRoutes.hpp"
#include "runtime/Scene.hpp"
#include "bridge/PrepareInputs.hpp"
#include "runtime/resources/Records.hpp"
#include "runtime/Exposure.hpp"
#include "CharacterCast.hpp"
#include <memory>
#include <span>
#include <utility>
namespace studio {
class Jobs;
enum class AssetUpdate { All, Stage, Actors };
struct OutputRead {
    uint32_t target{};
    Buffer* destination{}; // caller-owned, reclaim after slot retirement
    Buffer* depth{};       // optional D32 partner of a bound linear file output
};
// Native one-shot requests. submit fills in the token only after successful
// queue acceptance. A refused snapshot leaves the world and renderer live.
struct FrozenTicket {
    uint64_t id{};
    explicit operator bool()const noexcept{return id!=0;}
    bool operator==(const FrozenTicket&)const=default;
};
struct FreezeCamera {
    uint32_t target{};
    FrozenTicket result{};
};
struct FrozenRead {
    FrozenTicket source{};
    // Non-null receives RGBA16F at presentation retirement. Null delivers
    // to the current native capture sink. A saturated realtime sink leaves
    // the ticket Ready for retry without recording another raster pass.
    Buffer* destination{};
    // A stage is shadow, scene or readback. Zero defers without touching
    // the queue. Intermediate stages need no destination or encoder.
    uint32_t stages=UINT32_MAX;
    Buffer* depth{};       // optional parallel D32 destination on the final stage
};
enum class FrozenStage : uint8_t { Shadow,Scene,Readback,Complete };
enum class FrozenPhase : uint8_t { Copying, Ready, Rendering, Cancelling };
struct FrozenInfo {
    FrozenPhase phase{};
    FrozenStage next{};
    uint64_t id{},version{},frame{},tick{},world{},physicsGeneration{},sequence{},lowerSequence{};
    uint64_t program{},stage{},materials{};
    double seconds{};
    CaptureOutputs output{};
    CaptureTiming timing{};
    uint64_t copyBytes{},storageBytes{},assetBytes{},heldBytes{},coverageBytes{};
    uint32_t pipelineCount{},stream{},layers{1},batches{},views{};
    CaptureClip clip{};
    std::optional<CaptureClip> secondClip;
    bool depth{};
    VkExtent2D extent{};
};
struct FrozenBudget {
    uint32_t capacity{},live{};
    uint64_t limit{},reserved{},peak{},rejected{},cancelled{},captured{},drawn{},maxLag{};
    uint64_t stages{},submissions{},paused{},joined{},deliveries{};
    uint64_t measured{},gpuUs{},maxBatchUs{},overBudget{};
    uint64_t tailSubmissions{},tailGpuUs{},tailDraws{},tailReadbackBytes{},undelivered{};
};
struct ReadRequest {
    bool offscreenSample{},still{},photo{},depth{},desktop{};
    fs::path stillFile,sequenceFile,desktopFile;
    uint64_t id{},version{};
    double seconds{};
    CaptureOutputs options;
    CaptureTiming timing;
    std::vector<ExposureOp> exposure;
    std::span<const OutputRead> outputs{};
    OutputSet streams{}; // An untargeted native shutter broadcasts to all local consumers.
    std::span<FreezeCamera> freeze{};
    FrozenRead replay{};
};
struct OutputQueueStats {
    uint64_t submitted{},accepted{},rejected{},cancelled{},pending{},peakPending{};
    uint64_t heldBytes{},peakHeldBytes{},maxLagFrames{},delayedRetries{};
    uint64_t polls{},notReady{},earlyFrames{};
    uint64_t maxSampleLagFrames{}; // shutter to successful writer handoff, in presentation frames
};
struct DeferredTiming {
    uint64_t heldBytes{},version{};
    uint32_t count{},first{},next{},limitUs{};
    bool paused{},rejected{};
};
struct RenderTiming {
    uint64_t frame{};
    double total=-1,skin=-1,shadow=-1,scene=-1,post=-1,copy=-1,display=-1,exposure=-1,filter=-1;
    double userCompute{};
    double interpolation{}; // included in skin (first compute interval)
    uint32_t draws=0,filterDraws=0;
    uint64_t uploadBytes{},readbackBytes{};
    std::array<uint64_t,3> rawTicks{};
    uint64_t endTicks{};
    uint32_t timestampBits{};
    float periodNs{};
    bool calibrated{},separateProducer{};
    DeferredTiming deferred;
    uint32_t batches{},views{},phases{};
    uint64_t attachmentBytes{},overlapBytes{},remappedBytes{};
    gpu::outputs::OutputMetrics routes{};
    uint64_t frozenBytes{}; // device-to-device copies, excludes pinned old assets
    double frozenCopy{},frozenRaster{}; // raster includes its own readback
};
// The current authored binding cannot serve a new native window extent.
// Callers may await a different size or replace the program and retry.
struct WindowConfigurationError : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};
struct SceneRenderer {
    struct Impl;
    std::unique_ptr<Impl> impl;
    // Standalone callers loading masked actors before preparing the scene,
    // or using an authored shading package, supply the deployed native templates.
    SceneRenderer(Device&,VkExtent2D eyeSize,uint32_t shadowSize,std::filesystem::path nativeShaders={});
    ~SceneRenderer();
    SceneRenderer(const SceneRenderer&)=delete;
    // For a hot replacement, poll from the frame owner until ready. Continue
    // presenting the old scene while the job pool prepares larger pages.
    // Release the reservation after installing or rejecting that revision,
    // then keep polling releaseCast to hand off retired pages without waiting.
    bool reserveCast(CastView,Jobs&,uint64_t revision);
    void releaseCast(Jobs&)noexcept;
    void load(CastView,const Scene&,Jobs&,AssetUpdate change=AssetUpdate::All,
              std::span<const uint32_t> pressureMask={});
    void prepareShaders(const fs::path& spv,const GraphPlan& graph,const fs::path& pressureFolder={});
    void finishShaders(bool apply);
    bool updateConstants(const GraphPlan&);
    // A structural edit keeps the view and simulation resources live.
    void rebindCompute(const GraphPlan&);
    // Publish only binding changes between frames. A false result requires
    // prepareShaders. Invalid bindings throw before changing any live state.
    bool rebindOutputs(std::shared_ptr<const wire::OutputPlan>);
    // Same admitted program and bindings, only local graph nodes changed.
    bool rebindAlgorithms(const GraphPlan&);
    void resize(VkExtent2D eyeSize);
    void resetHistory();
    // A separate file sample borrows no presentation lease or pose. Its
    // requested graph must be independent of current XR predictions.
    enum class Destination {Present,FilesOnly};
    bool begin(uint32_t slot,Destination=Destination::Present);
    // Upload actor state and freeze all values used by recording. The renderer
    // can then record independently of the simulation and its mutable rigs.
    // Submit before the next begin/prepare, history reset, flush or reconfigure.
    // The token and in-flight frames must not outlive their Vulkan device.
    class Prepared {
        friend struct Impl;
        struct Inputs {
            PhysicsGpuPose gpu;
            DynamicsState dynamics;
            PhysicsRead simulation,previous;
            uint64_t version;
            uint32_t slot;
            bool water,soft,shadows,pressure,resetHistory;
            // A scene can enable the material with no live simulation grid.
            uint32_t padVertices()const noexcept{
                const auto nx=dynamics.padColumns,ny=dynamics.padRows;
                return soft&&nx>1&&ny>1?(nx-1)*(ny-1)*6:0;
            }
            uint32_t waterVertices()const noexcept{return water&&dynamics.fluidCount?40*40*6:0;}
        } info;
        uint64_t ticket{};
        Prepared(uint64_t t,uint32_t index,const DrawState& s)
            :info{s.physics.gpu,s.physics.dynamics,s.simulation,s.previous,s.version,index,
                  s.scene->water,s.scene->soft,s.graph->shadows,s.pressure!=nullptr,s.resetHistory},ticket(t){}
    public:
        Prepared(Prepared&& src) noexcept
            :info(std::move(src.info)),ticket(std::exchange(src.ticket,0)){}
        Prepared& operator=(Prepared&& src) noexcept{
            if(this!=&src){info=std::move(src.info);ticket=std::exchange(src.ticket,0);}
            return *this;
        }
        uint64_t version()const noexcept{return info.version;}
    };
    // Install before constructing pipelines. Stable indices are shared by
    // all generations. The host retains its device resources until detach.
    void setOutputs(std::span<const OutputAdapter>);
    void setOutputs(std::initializer_list<OutputAdapter> list){setOutputs(std::span(list));}
    // Stop admitting a managed output between frames. Poll until true
    // before destroying its owner. Outstanding work never stalls the others.
    bool detachOutput(uint32_t index);
    void setInputs(std::span<const resources::RecordSource>);
    bridge::PrepareInputs prepareInputs()const;
    std::span<const uint32_t> requestedInputs()const noexcept;
    Prepared prepare(uint32_t slot,CastView,const DrawState&,std::span<const AcquiredOutput> outputs={},
                     const resources::Records& records={});
    void draw(Prepared&&,const Viewport&,const ReadRequest&);
    void draw(uint32_t slot, CastView, const DrawState&,const Viewport&,
              const ReadRequest&);
    void flush();
    // Drain only authored, deferred cameras. This explicit end-of-take
    // barrier does not advance simulation, acquire a display or emit a frame.
    void finishCapture();
    void setCaptures(std::span<Capture* const>,bool realtime=false);
    void setCapture(Capture* writer,bool realtime=false){
        setCaptures(writer?std::span<Capture* const>(&writer,1):std::span<Capture* const>{},realtime);
    }
    std::span<const gpu::outputs::Stream> captureStreams()const noexcept;
    std::string_view captureName(uint32_t index)const;
    // Local encoder. A pause holds completed images and postpones scheduled
    // camera stages, never frame retirement. A manual camera still uses its
    // explicit stage allowance. finishCapture drains even a paused take.
    CaptureWarmup captureShape(bool depth,uint32_t index=0)const;
    void pauseOutput(bool,uint32_t index=0);
    bool cancelOutput(uint64_t version,uint32_t index=0);
    OutputQueueStats outputStats(uint32_t index=0)const;
    // Configure on the renderer thread before the first request. The limit
    // covers retained static allocations plus snapshot and raster storage.
    // Opaque Vulkan pipeline and descriptor handles are bounded by capacity.
    void snapshotBudget(uint32_t capacity,uint64_t bytes);
    FrozenBudget snapshotBudget()const noexcept;
    std::optional<FrozenInfo> snapshot(FrozenTicket)const noexcept;
    bool cancelSnapshot(FrozenTicket);
    void prepareFrames(CastView,const Scene&,const GraphPlan&);
    void updateSampling(const GraphPlan&);
    void prepareCapture(bool depth);
    void prepareExposure(const fs::path& folder,bool depth);
    void setTimingSink(std::function<void(const RenderTiming&)>);
    RenderTiming lastTiming()const;
    VkExtent2D extent()const;
    uint32_t vertexCount()const;
};
} // namespace studio
