// Identity belongs to a committed allocation group, not to a reused handle.
// Resolved scene parameters retain the original generation identifier.
static uint64_t nextGeneration()noexcept{
    static std::atomic_uint64_t serial{};
    return serial.fetch_add(1,std::memory_order_relaxed)+1;
}
static uint64_t allocationSize(VmaAllocator allocator,VmaAllocation allocation)noexcept{
    if(!allocation)return 0;
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(allocator,allocation,&info);
    return info.size;
}

#include "StageMaterials.inl"
struct Material { std::array<Parameter,3> maps;Params params; };
struct StaticStage {
    const uint64_t generation=nextGeneration();
    Buffer vertices,indices;
    uint32_t indexCount;
    uint64_t bytes;
    StaticStage(Buffer&& v,Buffer&& i,uint32_t count)
        :vertices(std::move(v)),indices(std::move(i)),indexCount(count),
         bytes(allocationSize(vertices.allocator,vertices.allocation)+
               allocationSize(indices.allocator,indices.allocation)){}
};
// Each immutable sampled allocation may outlive several sets of descriptors.
// The only mutable state is its graph-tracked layout on the owner thread.
struct MaterialImage {
    struct Key {
        std::optional<assets::Digest> encoded;
        uint32_t fallback;
        bool srgb;
        auto operator<=>(const Key&) const=default;
    };
    Key key;
    std::shared_ptr<Image> image;
};
struct StaticSurfaces {
    KernelRef shadowCutout;
    const uint64_t generation=nextGeneration();
    std::shared_ptr<const Buffer> indices;
    std::vector<MaterialImage> textures;
    std::vector<Material> materials;
    std::vector<SkinDraw> draws;
    uint64_t bytes{};
    void account()noexcept{
        bytes=allocationSize(indices->allocator,indices->allocation);
        for(const auto& entry:textures)bytes+=allocationSize(entry.image->allocator,entry.image->allocation);
    }
};

// Live and frozen cameras issue the same ordered draws. Immutable material
// views are leased by their surface generation until the slot has retired.
struct GeometryDraw {
    const KernelRef& solid;
    const KernelRef& grid;
    bridge::SceneParameters& inputs;
    VkBuffer animated{};
    bool depthOnly{};
    uint32_t padCount{},waterCount{};
    gpu::compute::Execution* computed{};
    const gpu::compute::FrozenGeometry* retained{};
    uint32_t slot{};
    KernelRef emission;
    std::span<const MaterialRange> ranges{};
};
static void drawGeometry(VkCommandBuffer cmd,render::Recorder& commands,const StaticStage& stage,
                         const StaticSurfaces& surfaces,const GeometryDraw& draw,uint32_t& count){
    using render::Draw;
    auto& inputs=draw.inputs;
    auto sequence=commands.sequence();
    const auto& plain=surfaces.materials.front();
    auto material=[&](const KernelRef& pipe,const Material& m,const Params& params){
        inputs[ports::baseMap]=m.maps[0];
        inputs[ports::normalMap]=m.maps[1];
        inputs[ports::metalMap]=m.maps[2];
        bridge::bindScene(sequence,pipe,inputs,params);
    };
    if(stage.indexCount){
        Draw::vertices(cmd,stage.vertices.handle);
        Draw::indices(cmd,stage.indices.handle);
        // Preserve primitive order and depth ties. Only material ranges split
        // the ordinary stage. The shadow stage remains one indexed draw.
        uint32_t first=0;
        auto solid=[&](uint32_t end){
            if(first==end)return;
            material(draw.solid,plain,plain.params);
            Draw{end-first,1,first}.record(cmd,true);++count;
        };
        for(const auto& m:draw.ranges){
            solid(m.first);
            inputs[ports::sourceImage]=m.views[draw.slot];
            bridge::bindScene(sequence,draw.emission,inputs,m.params);
            Draw{m.count,1,m.first}.record(cmd,true);++count;
            first=m.first+m.count;
        }
        solid(stage.indexCount);
    }
    if(draw.computed||draw.retained){
        Params data{};data.flags.x=4;
        material(draw.solid,plain,data);
        count+=draw.retained?draw.retained->draw(cmd):draw.computed->draw(cmd,draw.slot);
    }
    Draw::vertices(cmd,draw.animated);
    Draw::indices(cmd,surfaces.indices->handle);
    for(const auto& p:surfaces.draws){
        const auto& m=surfaces.materials[p.material];
        material(draw.depthOnly&&m.params.surface.w>0?surfaces.shadowCutout:draw.solid,m,m.params);
        Draw{p.count,1,p.first,0,p.vertexBase}.record(cmd,true);++count;
    }
    auto grid=[&](uint32_t kind,uint32_t vertices){
        if(!vertices)return;
        Params pc{};pc.flags.x=kind;
        material(draw.grid,plain,pc);
        Draw{vertices}.record(cmd);++count;
    };
    grid(2,draw.padCount);
    grid(3,draw.waterCount);
    Rendering::end(cmd);
}
