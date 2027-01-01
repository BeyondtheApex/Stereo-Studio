// Graphics objects live with one activated output plan. Shared world buffers
// and synchronization belong to Frame. A slot here stores only view data.
struct ViewSlot {
    bridge::SceneParameters args{};
    Buffer settings;
    float historyMix{};
    CaptureClip clip{};
    Image hdr,depth;
};
struct RasterPrograms {KernelRef scene,grid,develop,emission;};
struct ViewBatch {
    std::array<ViewSlot,Frames> slots;
    RasterPrograms programs;
    uint32_t mask{};
    std::unique_ptr<std::array<StereoView,shaderWidth>> fixedCameras;
    Coverage coverage;
    const RasterAlgorithm* algorithm{}; // An immutable override owned by RenderSet::graph.
    std::unique_ptr<Filters> filters;
    // Time slots are independent of both the layer count and queue latency.
    std::array<Image,2> display;
    uint32_t next{};
    uint32_t historyMask{}; // Per-layer validity, including a partial cold remap.
    uint32_t lanes()const noexcept{return mask?mask:1u;}
    std::vector<gpu::Id> scratch;
    gpu::Id settings{},photo{},styled{};
};
struct DepthSink {
    outputs::Routes routes;
    Image storage;
};
struct Sink {
    std::unique_ptr<DepthSink> depth;
    outputs::Routes routes;
    Image storage; // only allocated for a materialized, internally owned output
    KernelRef present;
    uint32_t adapter=outputs::none;
    Image* acquired{};
    gpu::Id result{};
};
struct Adapter {
    std::string name;
    std::vector<uint32_t> projections;
    outputs::Endpoint e;
    const OutputOps* ops;
    void* owner;
    bool optional,synchronizedReuse,managedByHost;
    bool eligible{},held{},disabled{};
    gpu::TimelinePoint last{};
    uint64_t rejectedGeneration{};
    OutputChange rejected{};
    bool managed()const noexcept{return managedByHost;}
    explicit Adapter(const OutputAdapter& src)
        :name(src.target.name),projections(src.target.projections.begin(),src.target.projections.end()),e(src.target),
         ops(src.ops),owner(src.owner),optional(src.optional),synchronizedReuse(src.synchronizedReuse),
         managedByHost(ops&&ops->acquire){
        e.name={};e.projections={};
    }
    outputs::Endpoint endpoint()const{
        auto out=e;out.name=name;out.projections=projections;
        return out;
    }
};
// A replaceable computation owns its input pages through the final GPU
// reader. Slot descriptors and projection bindings are prepared only once.
struct ComputeLayer {
    bool draws{};
    std::span<const VkDescriptorBufferInfo> palettes;
    std::vector<gpu::compute::Execution::Projection> projections;
    bridge::SceneSources::Plan sources;
    bridge::RecordInputs::Plan records;
    std::shared_ptr<gpu::compute::Execution> execution;
};
struct RenderSet {
    Pipelines common{};
    const uint64_t generation=nextGeneration();
    GraphPlan graph;
    ComputeLayer compute;
    std::shared_ptr<bridge::SamplePass> sampler;
    // Negotiation is fixed for this RenderSet. limits references endpoints;
    // adapter names and projection lists belong to the owning renderer.
    std::vector<outputs::Endpoint> endpoints;
    outputs::Capabilities limits;
    outputs::Plan plan;
    outputs::Plan::Phases selection;
    fs::path root,pressure;
    std::vector<ViewBatch> batches;
    std::vector<outputs::BatchImages> resources;
    std::unique_ptr<StageMaterials> materials;
    std::vector<Sink> sinks;
    std::vector<bool> routed;
    std::vector<KernelRef> native;
    uint32_t projectionAdapter=outputs::none;
    uint64_t ownedBytes{},minimumBytes{},historyBytes{},peakBytes{};
    bool explicitPlan()const{return bool(graph.outputs);}
    CaptureVulkanDepth projection(const outputs::Target& target,uint32_t slot)const{
        // Camera batches and XR batches use independent clip domains. The
        // routed layer, not the first pipeline, determines the conversion.
        std::array<CaptureClip,2> planes{};
        for(const auto& route:target.routes){
            const auto clip=batches[route.source.batch].slots[slot].clip;
            auto& plane=planes.at(route.layer);
            ensure(!plane.nearPlane||plane==clip,"Incompatible depth projections within one file layer");
            plane=clip;
        }
        CaptureVulkanDepth result{{},planes[0].nearPlane,planes[0].farPlane};
        if(target.layers==2&&planes[0]!=planes[1])result.second=planes[1];
        return result;
    }
    RenderSet()=default;
    RenderSet(const RenderSet&)=delete;
};
