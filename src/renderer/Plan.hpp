#pragma once
#include "contracts/generated/RendererIR.hpp"
#include "gpu/graph/RayScene.hpp"
#include "gpu/ImageFeatures.hpp"
#include "gpu/ArithmeticFeatures.hpp"
#include "gpu/MeshSupport.hpp"
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace studio {struct Device;struct Image;}
namespace studio::render {
// Native image format for hosts supplying external resources.
VkFormat formatOf(wire::RenderFormat);
struct RayRequirements {bool query{},trace{},indirect{};};
// Immutable, device-independent, and safe to prepare before selecting a device.
// There is no synthetic world ID. Publications are scoped to the host source.
class Plan {
public:
    struct Data;
    static Plan load(const std::filesystem::path& document);
    // Hosts can specialize offline templates using actual resource shapes.
    // The document locates the same immutable module cache as load().
    static Plan compile(wire::RendererIR&&,const std::filesystem::path& document);
    const wire::RendererIR& description()const;
    wire::RenderDiagnostics diagnostics()const{return description().diagnostics.value_or(wire::RenderDiagnostics{});}
    // An empty index is a declared external port culled by the plan. Unknown
    // names and owned resources are programming errors, including for callers
    // that only allocate inputs on demand.
    std::optional<uint32_t> findInput(std::string_view name)const;
    uint32_t input(std::string_view name)const;
    std::span<const uint32_t> accelerationInputs()const;
    uint32_t accelerationInput(std::string_view name)const;
    uint32_t output(std::string_view name)const;
    uint32_t workCount()const;
    // In the same order as Executor::stepMilliseconds, after dead work removal.
    std::string_view workName(uint32_t index)const;
    bool sameExtensions(const Plan&)const;
    RayRequirements rayRequirements()const;
    gpu::ImageFeatures imageFeatures()const;
    gpu::ArithmeticFeatures arithmeticFeatures()const;
    gpu::MeshFeatures meshRequirements()const;
    bool requiresSampledImageIndexing()const;
private:
    friend class Executor;
    friend class Table;
    friend class TextureStream;
    friend class TextureSlots;
    friend class Session;
    static Plan fromChecked(wire::RendererIR&&,const std::filesystem::path&);
    explicit Plan(std::shared_ptr<const Data> data):data_(std::move(data)){}
    std::shared_ptr<const Data> data_;
};

// A package may contain aliases for one retained module. Check each
// signature and vertex layout before any of them is selected for recording.
struct UnboundShader {
    const wire::RenderShader& shader;
    const wire::RenderStream* stream{};
};
void validateTemplates(std::span<const UnboundShader>,const std::filesystem::path& document);

// Completed polls a timeline before recording. Submitted admits published
// GPU dependencies immediately and leaves synchronization to the graph.
enum class Select { Completed, Submitted };
struct Input {
    uint32_t port;
    gpu::BufferView view;
    gpu::Producer producer;
    std::shared_ptr<const void> lease;
    gpu::SampledImage sample{};
    wire::RenderSemantic semantic{wire::RenderSemantic::Data};
    Select select{Select::Completed};
    // Optional index pin, independent of the physical image lease.
    std::shared_ptr<const void> indexLease{};
};
struct AccelerationInput {
    uint32_t port;
    gpu::RayScene::View view;
    Select select{Select::Submitted};
};
// Specialize one final color attachment to the actual negotiated format.
// The presentation owner supplies an already acquired image on each use.
// It owns the image, its views and binary semaphores until the receipt retires.
struct Surface {
    uint32_t output{};
    VkFormat format{};
    VkExtent2D extent{};
    bool operator==(const Surface& b)const{
        return output==b.output&&format==b.format&&extent.width==b.extent.width&&extent.height==b.extent.height;
    }
};
struct Destination {
    Image* image{};
    VkImageLayout release=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkSemaphore ready{},complete{};
    VkPipelineStageFlags2 waitStages=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    bool synchronizedReuse{};
};
struct Receipt {
    gpu::TimelinePoint point;
    uint32_t slot{};
    uint64_t generation{};
};
struct Sample {
    uint64_t origin{},epoch{},sequence{};
    double seconds{};
    int64_t predictedNs{};
    bool operator==(const Sample&)const=default;
};
struct PassCosts {
    uint64_t libraries{},instances{},created{},retained{},remapped{};
    uint64_t calls{},submitted{},cancelled{},resets{},historyBarriers{};
    uint64_t dispatches{},internalBarriers{},copyBytes{};
    uint64_t queueSubmissions{},recoverySubmissions{},hostPrefixes{},gpuWaits{},ownershipBarriers{};
    uint64_t importedBytes{},importedHandles{},quarantines{};
    uint64_t persistentBytes{},workspaceBytes{},loadNs{},createNs{};
};
struct Costs {
    PassCosts extensions{};
    uint64_t submissions{},draws{},dispatches{},copies{},pipelineBuilds{},descriptorWrites{};
    uint64_t guardBuilds{},guardDispatches{},pipelineHits{};
    uint64_t descriptorsAllocated{},lateDescriptorWrites{};
    uint64_t hierarchyBuilds{},hierarchyUpdates{},hierarchyReads{},traces{};
    // Physical hierarchy storage and per-version scratch requests, summed
    // across all local versions. Reused scratch pages are counted separately
    // as actual allocations by ResourceStats.
    uint64_t hierarchyBytes{},hierarchyScratchBytes{};
    uint64_t shaderTableBytes{},maxTraceStackBytes{}; // per trace reference and maximum pipeline stack
    uint64_t retainedCommandPools{},samplerBuilds{},samplerHits{};
    gpu::ResourceStats resources{};
    gpu::Stats graph{};
};

// A host may keep one cache across plan replacements on the same device.
// Immutable pipelines and shader tables are shared. Each executor owns
// its descriptor sets, resource leases and command slots. Evicting an entry
// drops the cache reference, never a reference held by a live submission.
class PipelineCache {
public:
    explicit PipelineCache(Device&,uint32_t capacity=256);
    ~PipelineCache();
    PipelineCache(const PipelineCache&)=delete;
    PipelineCache& operator=(const PipelineCache&)=delete;
    uint32_t size()const;
    void clear();
private:
    friend class Executor;
    friend struct Pipeline;
    friend struct Sampler;
    friend class Kernel;
    struct Data;
    Device& owner_;
    std::unique_ptr<Data> data_;
};

// Omitting host transfers leaves device publications and dependencies intact.
// A receipt without host copies never yields a readable span.
enum class HostCopies { Requested, Omit };

// One recording owner per executor. A host may interleave multiple executors
// on its existing Device. Busy slots return without waiting or altering state.
// A readback span expires on the next accepted recording to the same slot.
class Executor {
public:
    // A session can stage a compatible replacement without duplicating
    // temporal instances. It alone can guarantee an atomic handover.
    class Prior {
        friend class Session;
        friend class Executor;
        const Executor* value;
        explicit Prior(const Executor* owner):value(owner){}
    };
    Executor(Device&,const Plan&,uint32_t slots=3);
    Executor(PipelineCache&,const Plan&,uint32_t slots,std::optional<Surface>,const Prior&);
    Executor(PipelineCache&,const Plan&,uint32_t slots=3,std::optional<Surface> target={});
    ~Executor();
    Executor(const Executor&)=delete;
    Executor& operator=(const Executor&)=delete;
    // Validate one host publication without changing slots or advancing time.
    void checkDestination(const Destination&)const;
    bool inputReady(const Input&)const;
    bool inputReady(const AccelerationInput&)const;
    std::optional<Receipt> execute(uint32_t slot,std::span<const Input> inputs={},
                                   std::span<const AccelerationInput> acceleration={},
                                   HostCopies copies=HostCopies::Requested,const Sample* sample=nullptr);
    // For a Surface executor, the bound output is written in the original
    // raster pass. It cannot be republished, sampled, or read back by the plan.
    std::optional<Receipt> drawTo(uint32_t slot,Destination,std::span<const Input> inputs={},
                                 std::span<const AccelerationInput> acceleration={},const Sample* sample=nullptr);
    void resetHistories()noexcept;
    void resetHistory(std::string_view instance,std::string_view view={});
    // Pins only the selected allocation. Release all copies before reusing
    // its mutable slot. The borrowed Device must outlive every publication.
    Input publish(Receipt,uint32_t output,uint32_t consumerPort,Select=Select::Submitted)const;
    bool queueIdle()const;
    bool ready(Receipt);
    std::optional<std::span<const std::byte>> read(Receipt,uint32_t output);
    // Opt in before the first sample of interest. Query results never wait.
    // Optional per-step timestamps add boundary commands. Request them
    // explicitly and measure CPU submission in a separate run.
    void enableTiming(bool steps=false);
    uint32_t timedStepCount()const;
    bool stepMilliseconds(Receipt,std::span<double>);
    std::optional<double> gpuMilliseconds(Receipt);
    std::optional<double> externalMilliseconds(Receipt);
    // On-demand JSON for the most recent recording only. No waiting, query
    // reads or implicit output files. Empty when diagnostics are disabled.
    std::string inspection(Receipt)const;
    Costs costs()const;
private:
    friend class Session;
    void takeIdleCommands(Executor&)noexcept;
    struct State;
    std::unique_ptr<State> state_;
};
}
