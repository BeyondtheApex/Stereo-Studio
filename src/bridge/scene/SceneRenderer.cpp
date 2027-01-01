#include "SceneRenderer.hpp"
#include <exception>
#include "DeferredOutput.hpp"
#include "contracts/generated/Gpu.hpp"
#include "Stage.hpp"
#include "Filters.hpp"
#include "SkinBatch.hpp"
#include "CharacterImage.hpp"
#include "CharacterUpload.hpp"
#include "ExposurePass.hpp"
#include "gpu/graph/Transfers.hpp"
#include "bridge/compute/Execution.hpp"
#include "gpu/graph/OutputDevice.hpp"
#include "bridge/SamplePass.hpp"
#include "bridge/PhysicsBindings.hpp"
#include "bridge/SceneSources.hpp"
#include "bridge/ScenePrograms.hpp"
#include "bridge/RecordInputs.hpp"
#include "bridge/FrozenPhysics.hpp"
#include "gpu/Allocations.hpp"
#include "gpu/TimestampLayout.hpp"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include "CaptureReadback.hpp"
#include "runtime/World.hpp"
#include "runtime/Jobs.hpp"
#include "runtime/jobs/Schedule.hpp"
#include "capture/Sequence.hpp"
#include "capture/ColorTags.hpp"
#include <glm/gtc/matrix_transform.hpp>
#include <stb_image_write.h>
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <numeric>

namespace studio {
namespace {
using glm::vec3; using glm::vec4;using glm::mat4;using glm::uvec4;
constexpr VkFormat Hdr=VK_FORMAT_R16G16B16A16_SFLOAT, Ldr=VK_FORMAT_R8G8B8A8_UNORM, Depth=VK_FORMAT_D32_SFLOAT;
constexpr VkImageLayout Sampling=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
  CopySrc=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,CopyDst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
using render::KernelRef;
using render::Parameter;
using render::Rendering;
namespace ports=bridge::ports;
constexpr uint32_t QueryN=12; // optional interpolation, filters, frozen copy/raster and exposure
using contract::gpu::SceneData;
using contract::gpu::ExtendedScene;
using contract::gpu::Params;
namespace outputs=gpu::outputs;
constexpr uint32_t shaderWidth=uint32_t(std::size(ExtendedScene{}.core.eyeVP));
struct Pipelines {
    KernelRef skin,skinPressure,water,shadow;
};
// One transient pair shared by all submissions on the graphics queue.
// Each pass clears the multisample images and resolves into its own slot.
struct Coverage {
    VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT;
    VkResolveModeFlagBits depthMode=VK_RESOLVE_MODE_NONE;
    Image color,depth;
    void bind(gpu::Graph& g,std::vector<gpu::Binding>& uses){
        if(samples==VK_SAMPLE_COUNT_1_BIT)return;
        uses.push_back({gpu::bind(g,"MSAA color",color,gpu::Owner::History),gpu::Use::Color});
        uses.push_back({gpu::bind(g,"MSAA depth",depth,gpu::Owner::History),gpu::Use::Depth});
    }
    static Coverage create(Device& gpu,VkExtent2D size,uint32_t n,uint32_t layers){
        Coverage result;
        if(n==1)return result;
        ensure(std::has_single_bit(n)&&n<=VK_SAMPLE_COUNT_64_BIT,"Unsupported coverage count");
        result.samples=VkSampleCountFlagBits(n);
        auto make=[&](VkFormat format,VkImageUsageFlags usage){
            VkImageFormatProperties props{};
            usage|=VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
            STUDIO_VK(vkGetPhysicalDeviceImageFormatProperties(gpu.gpu,format,VK_IMAGE_TYPE_2D,
                VK_IMAGE_TILING_OPTIMAL,usage,0,&props));
            ensure((props.sampleCounts&result.samples)!=0&&size.width<=props.maxExtent.width&&
                size.height<=props.maxExtent.height&&props.maxArrayLayers>=layers,
                "Requested MSAA configuration unavailable on this device");
            return gpu.image(size,format,usage,layers,1,result.samples);
        };
        result.color=make(Hdr,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        result.depth=make(Depth,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        VkPhysicalDeviceDepthStencilResolveProperties resolve{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&resolve};
        vkGetPhysicalDeviceProperties2(gpu.gpu,&props);
        result.depthMode=(resolve.supportedDepthResolveModes&VK_RESOLVE_MODE_MIN_BIT)?
            VK_RESOLVE_MODE_MIN_BIT:VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        return result;
    }
};
#include "graph/DrawAssets.inl"
#include "graph/ViewResources.inl"
struct FrozenCamera;
struct Frame {
    render::Recorder commands;
    animation::Receipt animationUpload;
    FrozenCamera* delayedRead{};
    std::vector<FrozenCamera*> delayedWrites;
    uint64_t snapshotBytes()const noexcept;
    bool delayedEncoder{},consumer{};
    uint32_t replayStream{};
    DeferredTiming deferred;
    Buffer joints,weights,skinned,height,readDisplay,readDesktop;
    CaptureRing::Lease readback;
    Image shadow;
    gpu::outputs::OutputMetrics routes{};
    uint32_t batches{},views{};
    VkCommandPool pool{};VkCommandBuffer cmd{};
    gpu::TimelinePoint point{};VkQueryPool times{};
    struct Phase {uint32_t scene,filtered,post;};
    std::vector<Phase> ranges;
    gpu::TimestampLayout clockLayout;
    std::vector<uint64_t> ticks,queryStorage;
    bool pending{},computed{};
    // Empty during steady state. Only a change between submit and retire
    // takes a reference, even when several edits arrive before retirement.
    std::shared_ptr<ComputeLayer> previousCompute;
    std::shared_ptr<bridge::SamplePass> previousSampler;
    ReadRequest request;
    std::vector<ExposureRead> exposures;
    struct ReadTarget { Buffer* owner;uint64_t allocation; };
    std::vector<ReadTarget> targetReads;
    std::vector<AcquiredOutput> outputs;
    std::vector<VkImage> acquiredImages;
    std::vector<VkSemaphoreSubmitInfo> waits,signals;
    uint64_t serial{},uploadBytes{},readbackBytes{},historyBytes{};
    uint32_t draws{},filterDraws{};
    VkExtent2D desktopSize{};
    bool bgra{};
    float nearPlane{},farPlane{};
    PhysicsRead simulation,previous;
    bool sampled{};
};
static void beginPass(VkCommandBuffer cmd,Image* color,Image* depth,uint32_t mask=0,
                      Coverage* coverage=nullptr,VkImageView attachment={}){
    using render::Rendering;
    using wire::RenderLoad;
    VkRenderingAttachmentInfo out{},z{};
    const auto& main=*(color?color:depth);
    if(color){
        out=Rendering::attachment(attachment?attachment:color->view,false,RenderLoad::Clear,true);
        out.clearValue.color=attachment?VkClearColorValue{{0,0,0,1}}:VkClearColorValue{{.057f,.069f,.089f,1.f}};
    }
    if(depth){
        z=Rendering::attachment(depth->view,true,RenderLoad::Clear,true);
        z.clearValue.depthStencil={1,0};
    }
    if(coverage&&coverage->samples!=VK_SAMPLE_COUNT_1_BIT){
        auto resolve=[&](VkRenderingAttachmentInfo& info,Image& scratch,VkResolveModeFlagBits mode){
            Rendering::resolve(info,info.imageView,mode);
            info.imageView=scratch.view;
            info.storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        };
        resolve(out,coverage->color,VK_RESOLVE_MODE_AVERAGE_BIT);
        resolve(z,coverage->depth,coverage->depthMode);
    }
    Rendering{main.extent,mask,std::span(&out,color?1:0),depth?&z:nullptr}.begin(cmd);
}
#include "graph/FrozenCamera.inl"
#include "graph/FrozenQueue.inl"
#include "graph/OutputRecording.inl"
uint64_t Frame::snapshotBytes()const noexcept{
    uint64_t bytes=0;
    for(auto* job:delayedWrites)bytes+=job->info.copyBytes;
    return bytes;
}
#include "graph/SkinChange.inl"
#include "graph/SkinReserve.inl"
static void png(const fs::path& path,uint32_t w,uint32_t h,const void* data){
    if(!path.parent_path().empty())fs::create_directories(path.parent_path());
    std::ofstream file(path,std::ios::binary);
    photo::TaggedPng output{file};
    auto wr=[](void* ptr,void* bytes,int size){static_cast<photo::TaggedPng*>(ptr)->write(bytes,size_t(size));};
    ensure(file&&stbi_write_png_to_func(wr,&output,int(w),int(h),4,data,int(w*4))!=0&&bool(file),"Writing screenshot failed");
}
}
struct SceneRenderer::Impl : gpu::DeferredOwner<Impl> {
    Device& vk;
    const fs::path nativeShaders;
    render::PipelineCache pipelines;
    gpu::Graph scheduler;
    bridge::SceneSources sources;
    bridge::RecordInputs records;
    std::vector<gpu::Binding> bindings,sharedBindings;
    bool traceGraph=std::getenv("STUDIO_GPU_TRACE")!=nullptr;
    uint32_t primary=outputs::none,acquiredSlot=outputs::none,manual{};
    bool managed{},filesOnly{};
    StreamOutputs consumers{1};
    bool queued()const noexcept{
        return std::ranges::any_of(consumers,[](const auto& c){return c.queue.busy();});
    }
    bool pollCapture{};
    uint64_t polls{},notReady{},earlyFrames{};
    bool reserveReadback{},reserveDepth{};
    SequenceWriter shots;
    std::function<void(const RenderTiming&)> onRetire;
    VkExtent2D size;
    uint32_t shadowSize;
    FrozenQueue frozen;
    std::array<Frame,Frames> frame;
    SkinReserve reservation;
    std::shared_ptr<StaticStage> stageData;
    StageIndex stageIndex;
    std::shared_ptr<StaticSurfaces> surfaceData;
    std::unique_ptr<SkinChange> changingSkin;
    Buffer rest,zero,morphRanges,morphDeltas,correctedSkin,skinGroups;
    SkinLayout skinLayout;
    animation::Publisher animationSource;
    SkinStreams installed;
    uint32_t vertices{};
    std::vector<Adapter> adapters;
    std::unique_ptr<RenderSet> active,pending;
    uint64_t number{},preparedTicket{};
    bool invalidate=true;
    RenderTiming timings{};
    PFN_vkCmdBeginDebugUtilsLabelEXT markBegin{};
    PFN_vkCmdEndDebugUtilsLabelEXT markEnd{};
    explicit Impl(Device& gpu,VkExtent2D extent,uint32_t shadow,fs::path native)
        :DeferredOwner(gpu.dev),vk(gpu),nativeShaders(std::move(native)),pipelines(gpu),scheduler(gpu.graphQueue()),size(extent),shadowSize(shadow){}
    ~Impl();
    void init();
    void build(const fs::path&,const GraphPlan&,const fs::path&);
    ComputeLayer buildCompute(const GraphPlan&);
    void prepareTargets(RenderSet&,const bridge::ScenePrograms&);
    void history(RenderSet&);
    void filter(Frame&,ViewBatch&,uint32_t slot,size_t index);
    void activate();
    struct Assets;
    void install(Assets&);
    void retireSkin();
    void flush();
    void load(CastView,const Scene&,Jobs&,AssetUpdate,std::span<const uint32_t>);
    void descriptors(Frame&,ViewBatch&,ViewSlot&,const DrawState&,const Parameter& joints);
    void update(Frame&,uint32_t,CastView,const DrawState&,std::span<const AcquiredOutput>,bool);
    void models(Frame&,const Prepared::Inputs&,uint32_t batch,bool);
    void present(Frame&,uint32_t,uint32_t,Viewport);
    void route(Frame&,uint32_t,uint32_t,Image&);
    Prepared prepare(uint32_t,CastView,const DrawState&,bool prime=false,std::span<const AcquiredOutput> outputs={},
                     const resources::Records& values={});
    void draw(Prepared&&,const Viewport&,const ReadRequest&,bool prime=false);
    void retire(Frame&);
    void progress();
    void complete(Frame&);
    void drain();
    bool refreshOutput(uint32_t);
    bool beginOutputs(uint32_t);
    VkResult abandonOutputs()noexcept;
    void presentOutputs(const Frame&,bool);
    void marker(VkCommandBuffer cmd,const char* s,float r,float g,float b)const {
        if(markBegin){VkDebugUtilsLabelEXT l{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};l.pLabelName=s;l.color[0]=r;l.color[1]=g;l.color[2]=b;l.color[3]=1;
            markBegin(cmd,&l);}
    }
    void endMark(VkCommandBuffer cmd)const{if(markEnd)markEnd(cmd);}
};
SceneRenderer::Impl::~Impl(){
    frozen.slots.clear();
    if(pending)pending->compute.execution.reset();
    if(active)active->compute.execution.reset();
    for(auto& f:frame){
        f.previousCompute.reset();f.previousSampler.reset();
        if(f.pool)vkDestroyCommandPool(vk.dev,f.pool,nullptr);
        if(f.times)vkDestroyQueryPool(vk.dev,f.times,nullptr);
    }
    pending.reset();active.reset();
    changingSkin.reset();surfaceData.reset();stageData.reset();
}
void SceneRenderer::Impl::init(){
    markBegin=reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(vkGetDeviceProcAddr(vk.dev,"vkCmdBeginDebugUtilsLabelEXT"));
    markEnd=reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(vkGetDeviceProcAddr(vk.dev,"vkCmdEndDebugUtilsLabelEXT"));
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pool.queueFamilyIndex=vk.family;
    for(auto& f:frame){
        STUDIO_VK(vkCreateCommandPool(vk.dev,&pool,nullptr,&f.pool));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ai.commandPool=f.pool;ai.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(vk.dev,&ai,&f.cmd));
        f.height=vk.buffer(41*41*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        f.shadow=vk.image({shadowSize,shadowSize},Depth,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
    }
    zero=vk.buffer(128,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,true);std::array<uint32_t,32> zeros{};zero.write(zeros.data(),128);
}
#include "graph/ViewBuild.inl"
// The candidate owns its CPU data. Only the last task can publish it.
struct SceneRenderer::Impl::Assets {
    using Clock=std::chrono::steady_clock;
    using ImageKey=MaterialImage::Key;
    static double ms(Clock::time_point from){return std::chrono::duration<double,std::milli>(Clock::now()-from).count();}
    Impl& renderer;
    CastView actors;
    const Scene& config;
    std::span<const uint32_t> pressureMask;
    bool stageOnly,rebuildStage;
    uint32_t workers;
    Clock::time_point started=Clock::now(),prepared{};
    SkinUpload batch;
    std::vector<bridge::CharacterImage> decoded;
    std::vector<uint32_t> needed;
    std::map<ImageKey,std::shared_ptr<Image>> retained;
    struct DecodeSource {
        uint32_t index;
        // One copy per distinct format. Multiple materials may reference
        // the same encoded image, even via different texture indices.
        std::array<bool,2> pending{};
    };
    std::map<assets::Digest,DecodeSource> sources;
    size_t imageBytes{};
    Mesh stage;
    StageIndex layout;
    double roomMs{};

    ImageKey imageKey(int id,bool srgb,uint32_t solid)const{
        if(id<0)return {std::nullopt,solid,srgb};
        return {batch.textures.at(id)->encodedDigest,0,srgb};
    }
    void admit(){
        ensure((!stageOnly||renderer.surfaceData)&&(rebuildStage||renderer.stageData),"Partial update requires installed assets");
        if(stageOnly)return;
        batch.plan(actors,renderer.vk.props.limits);
        batch.mask.assign(pressureMask.begin(),pressureMask.end());
        decoded.resize(batch.textures.size());
        if(renderer.surfaceData)for(const auto& entry:renderer.surfaceData->textures)
            retained.emplace(entry.key,entry.image);
        // Keep the existing per-source admission budget even when a previous
        // generation supplies a ready texture. Decode each missing stream once.
        size_t admittedBytes=0;
        auto requireTexture=[&](int id,bool srgb){
            if(id<0)return;
            auto& block=decoded.at(id);
            block.admit(*batch.textures[id],admittedBytes);
            const auto key=imageKey(id,srgb,0);
            if(retained.contains(key))return;
            auto [source,added]=sources.try_emplace(*key.encoded,DecodeSource{uint32_t(id)});
            source->second.pending[srgb]=true;
            if(added){
                imageBytes+=block.bytes();
                needed.push_back(uint32_t(id));
            }
        };
        for(const auto& m:batch.materials){
            requireTexture(m.baseColorTexture,true);
            requireTexture(m.normalTexture,false);
            requireTexture(m.metallicRoughnessTexture,false);
        }
    }
    jobs::Extent streams()const{return {uint32_t(needed.size()),1};}
    void decode(uint32_t begin,uint32_t end,uint32_t){
        for(uint32_t j=begin;j<end;j++){
            const auto id=needed[j];
            decoded[id].decode(*batch.textures[id]);
        }
    }
    void buildStage(){
        const auto begin=Clock::now();
        stage=makeRoom(config,nullptr,&layout);
        roomMs=ms(begin);
    }
    void upload(){renderer.install(*this);}
    void run(Jobs& pool){
        admit();
        jobs::Schedule<Assets> plan;
        jobs::Task owner{"upload",{},{"assets.installed"},{jobs::write("renderer")},jobs::Affinity::Owner};
        if(!needed.empty()){
            plan.range<&Assets::decode,&Assets::streams>({"decode",{},{"textures"},{jobs::write("pixels")}});
            owner.inputs.push_back("textures");
            owner.storage.push_back(jobs::write("pixels"));
        }
        if(rebuildStage){
            plan.task<&Assets::buildStage>({"stage",{},{"mesh"},{jobs::write("geometry")}});
            owner.inputs.push_back("mesh");
            owner.storage.push_back(jobs::read("geometry"));
        }
        plan.task<&Assets::upload>(std::move(owner));
        plan.compile();
        prepared=Clock::now();
        std::vector<jobs::Timing> times(plan.tasks().size());
        const auto trace=[&]{
            for(size_t i=0;i<times.size();++i){
                const auto& t=times[i];
                const auto* result=t.outcome==jobs::Outcome::Failed?"failed":
                                   t.outcome==jobs::Outcome::Skipped?"skipped":"ok";
                std::printf("asset_task=%s result=%s ready_ns=%lld start_ns=%lld end_ns=%lld parts=%u mask=%llu\n",
                            plan.tasks()[i].name.c_str(),result,t.ready,t.start,t.end,t.partitions,t.workers);
            }
        };
        try{plan.run(pool,*this,Jobs::Mode::Automatic,times);}
        catch(...){trace();throw;}
        trace();
    }
};
void SceneRenderer::Impl::load(CastView c,const Scene& config,Jobs& jobs,AssetUpdate change,std::span<const uint32_t> pressureMask){
    // Bound overlap to one submitted generation even for back-to-back
    // installations without an intervening draw.
    retireSkin();
    Assets assets{*this,c,config,pressureMask,change==AssetUpdate::Stage,change!=AssetUpdate::Actors,jobs.count()};
    assets.run(jobs);
}
void SceneRenderer::Impl::retireSkin(){
    if(!changingSkin)return;
    STUDIO_VK(vk.wait(changingSkin->point,UINT64_MAX));
    reservation.complete(changingSkin->point);
    changingSkin.reset();
}
void SceneRenderer::Impl::install(Assets& a){
    using Clock=Assets::Clock;
    using ImageKey=Assets::ImageKey;
    auto ms=Assets::ms;
    auto& batch=a.batch;
    auto& stage=a.stage;
    auto pressureMask=a.pressureMask;
    const auto decodeMs=ms(a.prepared);
    auto* target=pending?pending.get():active.get();
    StageMaterials::Ranges rangesForStage;
    if(target&&target->materials&&(a.rebuildStage||pending))
        rangesForStage=target->materials->resolve(target->plan,a.rebuildStage?a.layout:stageIndex);
    auto publishStage=[&](std::shared_ptr<StaticStage> next)noexcept{
        stageData=std::move(next);
        if(a.rebuildStage)stageIndex=std::move(a.layout);
        if(!rangesForStage.empty())target->materials->ranges=std::move(rangesForStage);
    };
    // Immutable CPU streams can be compared while old frames are running.
    // Except for the explicitly retained immutable update below, drain the
    // old generation once before transferring or replacing resources.
    double drained=0;
    bool retired=false;
    auto retireFrames=[&]{
        if(retired)return;
        const auto begin=Clock::now();
        flush();
        drained=ms(begin);
        retired=true;
    };
    gpu::StagingBudget staging;
    bridge::character_upload::Geometry geometry(vk,staging);
    bridge::character_upload::Textures images(vk,staging);
    std::unique_ptr<SkinChange> patch;
    size_t deviceCopies=0;
    VkDeviceSize deviceBytes=0;
    double submitMs=0;
    size_t reusedImages=0,sharedBuffers=0,sharedBytes=0;
    size_t newFrameBuffers=0,keptFrameBuffers=0;
    VkDeviceSize frameOldBytes=0,frameNewBytes=0,frameKeptBytes=0;
    double geometryMs=0,imageMs=0,allocationMs=0,releaseMs=0,reservedMs=0;
    size_t reservedPages=0,retainedFrames=0;
    auto report=[&]{
        std::printf("asset_load_ms=%.6f drain_ms=%.6f plan_ms=%.6f decode_room_ms=%.6f room_ms=%.6f "
                    "buffer_ms=%.6f buffer_immediate_ms=%.6f image_ms=%.6f image_immediate_ms=%.6f "
                    "geometry_bytes=%zu texture_bytes=%zu buffer_submits=%zu image_submits=%zu reused_images=%zu "
                    "reused_buffers=%zu reused_geometry_bytes=%zu reused_stage=%u buffer_copies=%zu image_copies=%zu "
                    "staging_peak_bytes=%llu staging_peak_allocated=%llu staging_largest_bytes=%llu staging_budget_bytes=%llu "
                    "frame_allocations=%zu frame_reused=%zu frame_new_bytes=%llu frame_reused_bytes=%llu frame_peak_bytes=%llu "
                    "frame_allocate_ms=%.6f frame_release_ms=%.6f frame_reserved=%zu frame_background_ms=%.6f "
                    "frame_retained=%zu "
                    "skin_point=%llu skin_submit_ms=%.6f geometry_staged_bytes=%llu geometry_copied_bytes=%llu copy_commands=%zu\n",
                    ms(a.started),drained,std::chrono::duration<double,std::milli>(a.prepared-a.started).count(),
                    decodeMs,a.roomMs,geometryMs,geometry.queueMs,imageMs,images.queueMs,
                    size_t(geometry.bytes),size_t(images.bytes),geometry.submits,images.submits,reusedImages,
                    sharedBuffers,sharedBytes,unsigned(!a.rebuildStage),geometry.copies,images.copies,
                    staging.peakBytes,staging.peakAllocated,staging.largest,staging.minimum,
                    newFrameBuffers,keptFrameBuffers,frameNewBytes,frameKeptBytes,frameOldBytes+frameNewBytes,
                    allocationMs,releaseMs,reservedPages,reservedMs,retainedFrames,
                    changingSkin?changingSkin->point.value:0ull,submitMs,geometry.bytes-deviceBytes,deviceBytes,
                    changingSkin?deviceCopies:geometry.copies);
    };
    std::printf("staging_image_bytes=%zu workers=%u images=%zu stage_vertices=%zu\n",
                a.imageBytes,a.workers,a.needed.size(),stage.vertices.size());
    auto uploadRanges=[&](const SkinUpload::Ranges& parts,VkBufferUsageFlags flags){
        retireFrames();
        const auto begin=Clock::now();
        const auto bytes=parts.bytes;
        if(&parts==&batch.shapes||&parts==&batch.deltas)flags|=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        auto dest=geometry.stage(vk.buffer(bytes,flags|VK_BUFFER_USAGE_TRANSFER_DST_BIT),bytes,[&](Buffer& host){
            parts.fill(host.mapped);
            // Lead is the first unique asset. Instances sharing this rest buffer
            // use the same static mask; the compute shader checks actor == 0.
            if(!pressureMask.empty()&& &parts==&batch.rest){
                auto* restData=static_cast<CharacterVertex*>(host.mapped);
                const auto count=a.actors[0].character->vertices().size();
                for(size_t i=0;i<count;++i)restData[i].position.w=0;
                for(auto i:pressureMask){
                    ensure(i<count,"Hand pressure mask references missing source vertex");
                    restData[i].position.w=1;
                }
            }
            STUDIO_VK(vmaFlushAllocation(host.allocator,host.allocation,0,bytes));
        });
        geometryMs+=ms(begin);
        return dest;
    };

    auto upload=[&](const auto& data,VkBufferUsageFlags flags){
        SkinUpload::Ranges parts;parts.add(data);return uploadRanges(parts,flags);
    };
    auto finishGeometry=[&]{
        // Upload the actor rest data first. Its admitted size allows small
        // stage streams and the remaining mesh ranges to share a batch.
        std::shared_ptr<Buffer> stageVertices,stageIndices;
        if(a.rebuildStage){
            if(!stage.vertices.empty())stageVertices=upload(stage.vertices,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            if(!stage.indices.empty())stageIndices=upload(stage.indices,VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        }
        retireFrames();
        const auto begin=Clock::now();
        geometry.flush();
        geometryMs+=ms(begin);
        if(!a.rebuildStage)return stageData;
        return std::make_shared<StaticStage>(
            stageVertices?std::move(*stageVertices):Buffer{},stageIndices?std::move(*stageIndices):Buffer{},
            uint32_t(stage.indices.size()));
    };
    if(a.stageOnly){
        publishStage(finishGeometry());
        invalidate=true;report();return;
    }
    auto nextSurfaces=std::make_shared<StaticSurfaces>();
    nextSurfaces->draws=std::move(batch.layout.draws);
    // The stage has always approximated imported Blend with a .34 cutout.
    // Both camera passes must use that exact rule, including equality.
    auto cutoff=[](const CharacterMaterial& m){
        using Alpha=CharacterMaterial::AlphaMode;
        return m.alphaMode==Alpha::Opaque?0.f:m.alphaMode==Alpha::Mask?m.alphaCutoff:.34f;
    };
    if(std::any_of(nextSurfaces->draws.begin(),nextSurfaces->draws.end(),[&](const SkinDraw& draw){
            return cutoff(batch.materials[draw.material-1])>0;
        })){
        ensure(!nativeShaders.empty()||target,"Masked actor requires native scene templates");
        const auto& folder=nativeShaders.empty()?target->root:nativeShaders;
        nextSurfaces->shadowCutout=bridge::ScenePrograms(pipelines,folder).raster(
            "shadowCutoutVertex","shadowCutoutDepth",VK_FORMAT_UNDEFINED,true,0);
    }
    // A failed candidate never moves storage out of the live scene. A missing
    // replacement means reuse, while an empty Buffer explicitly clears a lane.
    auto keep=[&](const Buffer& old){
        ++sharedBuffers;
        sharedBytes+=old.bytes;
    };
    auto update=[&](const Buffer& old,const SkinStreams::Ranges& current,
                    const SkinStreams::Ranges& prior,bool needed=true,bool compatible=true)->std::shared_ptr<Buffer>{
        if(!needed)return std::make_shared<Buffer>();
        if(compatible&&old.handle&&current==prior){
            keep(old);
            return {};
        }
        return uploadRanges(current,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    };
    auto newRest=update(rest,batch.rest,installed.rest,true,batch.mask==installed.mask);
    if(surfaceData&&batch.indices==installed.indices){
        nextSurfaces->indices=surfaceData->indices;
        keep(*nextSurfaces->indices);
    }else nextSurfaces->indices=uploadRanges(batch.indices,VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    const size_t channels=size_t(batch.layout.channels)+(pressureMask.empty()?0:sizeof(PressurePacket)/sizeof(float));
    ensure(channels<=vk.props.limits.maxStorageBufferRange/sizeof(float)&&
           (pressureMask.empty()||batch.layout.channels<0x01000000u),"Hand pressure exceeds skin storage limit");
    auto compatible=[&](const Buffer& old,VkDeviceSize bytes,VkBufferUsageFlags usage,bool host){
        return bytes?old.handle&&old.allocator==vk.allocator&&old.bytes==bytes&&old.usage==usage&&
                     bool(old.mapped)==host&&!old.concurrent:!old.handle;
    };
    constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    constexpr auto skinUsage=SkinReserve::usage;
    const auto jointBytes=size_t(batch.layout.joints)*sizeof(mat4);
    const auto vertexBytes=size_t(batch.layout.vertices)*sizeof(SurfaceVertex);
    const auto weightBytes=channels*sizeof(float);
    auto& pages=reservation.ready;
    const bool prepared=pages&&std::ranges::all_of(pages->values,[&](const Buffer& b){
        return compatible(b,vertexBytes,skinUsage,false);
    });
    // The normal begin(slot) remains the only writer of mapped animation
    // data. An old command either keeps its slot storage or pins all of its
    // replaced buffers through the subsequent transfer on this same queue.
    if(!retired&&!a.rebuildStage&&!pending&&!preparedTicket&&active&&a.needed.empty()&&
       !queued()&&!frozen.stats.live&&morphRanges.handle&&morphDeltas.handle&&batch.layout.morphs&&
       installed.groups.empty()==batch.groups.empty()&&
       (batch.layout.sleeves?correctedSkin.handle&&batch.corrections==installed.corrections:!correctedSkin.handle)&&
       std::ranges::all_of(frame,[&](const Frame& f){
           if(f.pending&&(f.simulation||f.previous||f.consumer||f.computed||f.sampled||f.request.still||
              f.request.desktop||!f.request.exposure.empty()||!f.request.outputs.empty()))return false;
           return prepared||(compatible(f.joints,jointBytes,storage,true)&&
                  compatible(f.skinned,vertexBytes,skinUsage,false)&&compatible(f.weights,weightBytes,storage,true));
       })){
        patch=std::make_unique<SkinChange>(vk);
        patch->plan(0,morphRanges,installed.shapes,batch.shapes);
        patch->plan(1,morphDeltas,installed.deltas,batch.deltas);
        SkinStreams::Ranges prior,current;
        prior.add(installed.groups);current.add(batch.groups);
        patch->plan(2,skinGroups,prior,current);
        if(!patch->sources.bytes||patch->sources.bytes>staging.limit())patch.reset();
    }
    std::shared_ptr<Buffer> ranges,deltas,corrections,groups;
    auto nextStage=stageData;
    if(patch){
        const auto begin=Clock::now();
        patch->prepare(staging);
        geometry.bytes=patch->host.bytes+patch->copied;
        geometry.copies=patch->writes;
        deviceCopies=patch->commands;
        deviceBytes=patch->copied;
        if(!patch->lanes[0].current)keep(morphRanges);
        if(!patch->lanes[1].current)keep(morphDeltas);
        if(!patch->lanes[2].current&&skinGroups.handle)keep(skinGroups);
        if(correctedSkin.handle)keep(correctedSkin);
        geometryMs+=ms(begin);
    }else{
        ranges=update(morphRanges,batch.shapes,installed.shapes,batch.layout.morphs!=0);
        deltas=update(morphDeltas,batch.deltas,installed.deltas,batch.layout.morphs!=0);
        corrections=update(correctedSkin,batch.corrections,installed.corrections,batch.layout.sleeves);
        if(batch.groups.empty())groups=std::make_shared<Buffer>();
        else if(skinGroups.handle&&batch.groups==installed.groups)keep(skinGroups);
        else groups=upload(batch.groups,storage|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        nextStage=finishGeometry();
    }
    std::vector<MaterialImage> fresh;
    std::map<ImageKey,size_t> cache;
    auto textureFor=[&](int id,bool srgb,uint32_t solid)->VkImageView{
        const auto key=a.imageKey(id,srgb,solid);
        auto [pos,added]=cache.try_emplace(key,fresh.size());
        if(!added)return fresh[pos->second].image->view;
        if(auto found=a.retained.find(key);found!=a.retained.end()){
            ++reusedImages;
            fresh.push_back({key,found->second});
            return found->second->view;
        }
        const auto begin=Clock::now();
        int w=1,h=1;
        const void* pixels=&solid;
        auto* source=id>=0?&a.sources.at(*key.encoded):nullptr;
        if(source){
            auto& block=a.decoded.at(source->index);w=block.w;h=block.h;
            pixels=block.pixels.get();ensure(pixels!=nullptr,"Missing decoded image");
        }
        auto im=bridge::character_upload::texture(vk,uint32_t(w),uint32_t(h),srgb);
        auto ready=images.stage(std::move(im),size_t(w)*h*4,[&](Buffer& buf){buf.write(pixels,buf.bytes);});
        // UploadBatch copied the source synchronously. Its staging allocation
        // and destination own the transfer until device completion.
        if(source){
            source->pending[srgb]=false;
            if(!source->pending[!srgb])a.decoded[source->index].pixels.reset();
        }
        imageMs+=ms(begin);
        fresh.push_back({key,std::move(ready)});
        return fresh.back().image->view;
    };
    uint32_t count=uint32_t(batch.materials.size()+1);
    std::vector<Material> next;
    // The next pose upload and skin dispatch follow retirement of their own
    // slot. Preserve allocations only, never the old animation version.
    auto replacement=[&](const Buffer& old,VkDeviceSize bytes,VkBufferUsageFlags usage,bool host)
        ->std::optional<Buffer>{
        frameOldBytes+=old.bytes;
        if(!bytes)return Buffer{}; // An absent channel clears its old slot on commit.
        if(compatible(old,bytes,usage,host)){
            ++keptFrameBuffers;
            frameKeptBytes+=bytes;
            return std::nullopt;
        }
        ++newFrameBuffers;
        frameNewBytes+=bytes;
        return vk.buffer(bytes,usage,host);
    };
    std::array<std::optional<Buffer>,Frames> joints,animated,weights;
    if(prepared)reservedMs=pages->allocationMs;
    {
        for(uint32_t i=0;i<count;++i){
            CharacterMaterial m=i?batch.materials[i-1]:CharacterMaterial{};
            Material slot{};
            slot.params.base=m.baseColor;
            slot.params.surface={m.roughness,m.metallic,m.normalScale,cutoff(m)};slot.params.flags.x=i?1u:0u;
            slot.params.flags.w=m.kind==CharacterMaterial::Kind::Nail ? 1u : 0u;
            const auto base=textureFor(m.baseColorTexture,true,0xffffffff);
            const auto normal=textureFor(m.normalTexture,false,0xffff8080);
            const auto metal=textureFor(m.metallicRoughnessTexture,false,0xffffffff);
            const auto id=nextSurfaces->generation;
            auto map=[&](VkImageView view,bool srgb){
                return Parameter::image(view,VK_IMAGE_VIEW_TYPE_2D,srgb?VK_FORMAT_R8G8B8A8_SRGB:Ldr,VK_SAMPLE_COUNT_1_BIT,id);
            };
            slot.maps={map(base,true),map(normal,false),map(metal,false)};
            next.push_back(slot);
        }
        const auto queued=Clock::now();
        images.flush();
        imageMs+=ms(queued);
        const auto allocating=Clock::now();
        for(size_t i=0;i<Frames;i++){
            const auto& slot=frame[i];
            ensure(patch||!slot.pending,"Animation buffers require a retired frame");
            weights[i]=replacement(slot.weights,weightBytes,storage,true);
            joints[i]=replacement(slot.joints,jointBytes,storage,true);
            if(prepared){
                retainedFrames+=size_t(slot.pending);
                frameOldBytes+=slot.skinned.bytes;
                frameNewBytes+=vertexBytes;
                ++newFrameBuffers;
                ++reservedPages;
            }else animated[i]=replacement(slot.skinned,vertexBytes,skinUsage,false);
        }
        allocationMs=ms(allocating);
    }
    // Material views are independent of the graph import order.
    std::ranges::sort(fresh,{},&MaterialImage::key);
    nextSurfaces->materials=std::move(next);nextSurfaces->textures=std::move(fresh);
    nextSurfaces->account();
    if(patch){
        const auto begin=Clock::now();
        patch->surfaces=surfaceData;
        patch->enqueue();
        changingSkin=std::move(patch);
        submitMs=ms(begin);geometryMs+=submitMs;++geometry.submits;
    }
    surfaceData=std::move(nextSurfaces);publishStage(std::move(nextStage));
    if(newRest)rest=std::move(*newRest);
    if(ranges)morphRanges=std::move(*ranges);
    if(deltas)morphDeltas=std::move(*deltas);
    if(corrections)correctedSkin=std::move(*corrections);
    if(groups)skinGroups=std::move(*groups);
    vertices=batch.layout.vertices;
    skinLayout=std::move(batch.layout);
    animationSource.installed(skinLayout);
    installed=std::move(batch);
    const auto releasing=Clock::now();
    for(size_t i=0;i<Frames;i++){
        if(prepared){
            if(weights[i])pages->weights[i]=std::move(frame[i].weights);
            if(joints[i])pages->joints[i]=std::move(frame[i].joints);
            std::swap(frame[i].skinned,pages->values[i]);
        }else if(animated[i])frame[i].skinned=std::move(*animated[i]);
        if(weights[i])frame[i].weights=std::move(*weights[i]);
        if(joints[i])frame[i].joints=std::move(*joints[i]);
    }
    if(prepared)reservation.retire(changingSkin?changingSkin->point:gpu::TimelinePoint{});
    releaseMs=ms(releasing);
    invalidate=true;
    report();
    size_t triangles=0;
    for(const auto& draw:surfaceData->draws)triangles+=draw.count/3;
    std::printf("avatar_vertices=%u triangles=%zu material_count=%zu palette_count=%u room_triangles=%u actors=%zu meshes=%zu bind_vertices=%zu skin_groups=%u\n",
                vertices,triangles,batch.materials.size(),skinLayout.joints,stageData->indexCount/3,a.actors.size(),installed.rest.parts.size(),installed.rest.bytes/sizeof(CharacterVertex),skinLayout.groups);
}
void SceneRenderer::Impl::descriptors(Frame& f,ViewBatch& batch,ViewSlot& v,const DrawState& s,
                                 const Parameter& joints){
    auto& args=v.args;
    const auto& source=s.physics.gpu;
    const auto& dyn=s.physics.dynamics;
    const auto generation=active->generation;
    auto buffer=[&](const Buffer& b){return Parameter::buffer(b.handle?b:zero);};
    auto external=[&](VkDescriptorBufferInfo b){return b.buffer?Parameter::buffer(b):buffer(zero);};
    args[ports::world]=buffer(v.settings);
    args[ports::solved]=external({source.buffer,0,source.bytes});
    args[ports::rest]=buffer(rest);args[ports::jointWorld]=joints;args[ports::skinned]=buffer(f.skinned);
    args[ports::sunMap]=Parameter::image(f.shadow,VK_IMAGE_VIEW_TYPE_2D,generation);
    args[ports::linearScene]=bridge::arrayImage(batch.filters?batch.filters->display(v.hdr):v.hdr,generation);
    args[ports::zBuffer]=bridge::arrayImage(v.depth,generation);
    if(batch.display[0].view){
        args[ports::monitor]=bridge::arrayImage(batch.display[batch.next],generation);
        args[ports::pastColor]=bridge::arrayImage(batch.display[batch.next^1],generation);
    }
    args[ports::pad]=external(dyn.pad);args[ports::liquid]=external(dyn.fluid);args[ports::heights]=buffer(f.height);
    args[ports::shapeRows]=buffer(morphRanges);args[ports::shapeDeltas]=buffer(morphDeltas);args[ports::shapeWeights]=buffer(f.weights);
    args[ports::correctedSkin]=buffer(correctedSkin);args[ports::batches]=buffer(skinGroups);
}
void SceneRenderer::Impl::update(Frame& f,uint32_t slot,CastView actors,const DrawState& s,
                            std::span<const AcquiredOutput> acquired,bool prime){
    ensure(active&&active->explicitPlan()==bool(s.graph->outputs),"Draw and output plan modes differ");
    auto& set=*active;
    const auto& cfg=*s.scene;const auto& graph=*s.graph;
    const auto& l=cfg.light;const auto& look=cfg.look;
    ExtendedScene extended{};
    auto& c=extended.core;
    vec3 key=glm::normalize(l.key);
    const auto& world=*cfg.world;
    const vec3 center=world.center;
    const float radius=world.shadowRadius;
    auto lightView=glm::lookAtRH(center+key*(radius*2.f),center,std::abs(key.y)>.99f?vec3(0,0,-1):vec3(0,1,0));
    auto proj=glm::orthoRH_ZO(-radius,radius,-radius,radius,.01f,radius*4.f);proj[1][1]*=-1;
    c.lightVP=proj*lightView;
    c.userValues=cfg.userValues;
    c.key={key,l.keyPower};c.keyRGB={l.color,l.sky};c.sky={l.bounce,l.rim};
    c.control={l.skin,l.roughness,l.softness/float(shadowSize),0.f};
    c.prop={s.physics.prop.position,cfg.physics.enableProp?cfg.physics.propRadius:0.f};
    c.hand={s.physics.hand.position,cfg.physics.enableHand?cfg.physics.handRadius:0.f};
    c.paint={cfg.propColor,float(cfg.showProxy)};
    c.look={look.exposure+s.exposureOffset,look.contrast,look.saturation,look.temperature};
    c.film={look.vignette,look.glow,look.grain,s.time};c.lens={s.focusOverride>0?s.focusOverride:look.focus,look.blur,s.views.nearPlane,s.views.farPlane};
    c.flags={vertices,uint32_t(s.physics.gpu.deviceSolved),uint32_t(look.style),0};
    const auto& dyn=s.physics.dynamics;
    c.apparatus={cfg.physics.fluidCenter,cfg.physics.tableTop,float(cfg.physics.enableFluid)};
    c.count={world.lights,s.physics.gpu.bodyCount,0,0};
    const bool mounted=world.lightParents!=uvec4(0);
    if(mounted)extended.lightParents=world.lightParents;
    f.uploadBytes=0;
    if(s.pressure&&!set.common.skinPressure)throw std::logic_error("Missing hand pressure shader");
    const bool computed=!prime&&!set.compute.palettes.empty();
    // This slot owns its CPU palette. A computed palette is still an
    // external lease and has no stable identity across retirements.
    const auto joints=computed?Parameter::buffer(set.compute.palettes[slot]):Parameter::buffer(f.joints);
    ensure(joints.bytes.range==f.joints.bytes,"Skin palette does not match the installed cast");
    f.animationUpload=skinLayout.upload(animationSource,actors,f.joints,f.weights,f.uploadBytes,s.pressure,
                                        s.version,!computed||set.compute.sources.palette);
    c.count.z=f.animationUpload.morphs.count;c.count.w=f.animationUpload.flags;
    c.lamps=world.points;
    c.simulation={dyn.fluidRadius,float(dyn.padColumns),float(dyn.padRows),float(dyn.fluidCount)};
    #include "graph/ViewUpdate.inl"
}
void SceneRenderer::Impl::models(Frame& f,const Prepared::Inputs& s,uint32_t batch,bool shadow){
    auto& b=active->batches[batch];
    auto& v=b.slots[s.slot];
    auto cmd=f.cmd;
    beginPass(cmd,shadow?nullptr:&v.hdr,shadow?&f.shadow:&v.depth,
              shadow?0:active->plan.batches[batch].mask,shadow?nullptr:&b.coverage);
    GeometryDraw draw{shadow?active->common.shadow:b.programs.scene,b.programs.grid,v.args,f.skinned.handle,shadow};
    if(!shadow){
        draw.padCount=s.padVertices();
        draw.waterCount=s.waterVertices();
        if(auto* m=active->materials.get()){
            draw.ranges=m->ranges[active->plan.batches[batch].pipeline];
            draw.emission=b.programs.emission;
            draw.slot=s.slot;
        }
    }
    if(f.computed&&active->compute.draws){draw.computed=active->compute.execution.get();draw.slot=s.slot;}
    drawGeometry(cmd,f.commands,*stageData,*surfaceData,draw,f.draws);
}
#include "graph/OutputDraw.inl"
void SceneRenderer::Impl::filter(Frame& f,ViewBatch& b,uint32_t slot,size_t i){
    auto& v=b.slots[slot];
    auto& filters=b.filters;
    auto cmd=f.cmd;
    const auto& step=filters->plan->steps[i];
    const auto& pass=filters->passes[i];
    auto& output=filters->image(v.hdr,step.output);
    marker(cmd,step.kernel.c_str(),.53f,.43f,.8f);
    beginPass(cmd,&output,nullptr,b.mask);
    auto& args=v.args;
    constexpr std::array inputs{ports::passA,ports::passB,ports::passC};
    for(size_t j=0;j<inputs.size();++j)
        args[inputs[j]]=bridge::arrayImage(filters->image(v.hdr,step.inputs[j]),active->generation);
    bridge::bindScene(f.commands,pass.pipeline,args,Params{pass.outA,pass.bc,{}});
    render::Draw{3}.record(cmd);++f.draws;++f.filterDraws;
    Rendering::end(cmd);
    endMark(cmd);
}
SceneRenderer::Prepared SceneRenderer::Impl::prepare(uint32_t slot,CastView c,const DrawState& s,bool prime,std::span<const AcquiredOutput> acquired,
                                             const resources::Records& values){
    auto& f=frame.at(slot);ensure(!f.pending,"Frame slot not retired");
    ensure(s.scene&&s.graph,"Draw requires a scene and render graph");
    if(!prime&&(managed||filesOnly))ensure(acquiredSlot==slot,"Frame slot does not own the output acquisitions");
    preparedTicket=0;
    if(s.simulation){
        ensure(!prime && bridge::PhysicsImports::compatible(vk.graphQueue(),*s.simulation),
               "Incompatible simulation device, queue or completion point");
        ensure(s.simulation->owns(s.physics),"Draw does not match its simulation sample");
    }else ensure(!s.physics.gpu.buffer&&!s.physics.dynamics.pad.buffer&&!s.physics.dynamics.fluid.buffer,
                 "Physical buffers require a live simulation publication");
    const auto upload=[&](const DrawState& source){
        update(f,slot,c,source,acquired,prime);
        if(!prime&&!active->compute.records.empty())f.uploadBytes+=active->compute.records.upload(slot,source.version,values);
        static std::atomic_uint64_t next{};
        preparedTicket=next.fetch_add(1,std::memory_order_relaxed)+1;
        return Prepared(preparedTicket,slot,source);
    };
    // A ticket belongs to one preparation on one renderer. Reusing the slot
    // after reconfiguration or superseding it invalidates the previous token.
    if(!s.previous||!active->sampler)return upload(s);
    ensure(s.simulation && !prime,"Interpolation needs two physics leases");
    DrawState blended=s;
    active->sampler->prepare(slot,s.previous,s.simulation,s.simulationBlend,blended.physics);
    return upload(blended);
}
void SceneRenderer::Impl::draw(Prepared&& prepared,const Viewport& area,
                          const ReadRequest& source,bool prime){
    ensure(prepared.ticket && prepared.ticket==preparedTicket,"Stale, foreign or already recorded frame");
    auto& s=prepared.info;
    ensure(source.version==s.version,"Output request and prepared frame differ");
    const auto& plan=active->plan;
    const bool autoShutter=plan.frozen&&!source.freeze.empty()&&!prime;
    OutputRecording recording;
    bool deliver=false;
    const auto& request=prime?source:recording.prepare(source,*active,consumers,frozen,vk,s.slot,number,deliver);
    const auto slot=s.slot;
    auto& f=frame.at(slot);
    if(!prime){
        ensure((adapters.empty()&&!filesOnly)||filesOnly==request.offscreenSample,"Frame destination changed after acquisition");
        ensure(!request.offscreenSample||(!request.desktop&&!request.still),
               "File samples cannot read an unrendered display");
        for(size_t i=0;i<adapters.size();++i){
            const auto& out=f.outputs[i];
            if(!out.image)continue;
            const auto& a=adapters[i];
            if(a.ops&&a.ops->current)
                ensure(a.ops->current(a.owner,out),"Output no longer matches its acquired image or prediction");
            ensure(out.image->handle==f.acquiredImages[i],"Acquired target changed before submission");
        }
        if(request.desktop){
            ensure(primary!=outputs::none&&f.outputs[primary].image,"Desktop read requires an acquired output");
            ensure(f.outputs[primary].image->usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT,"Desktop image is not readable");
        }
    }
    if(request.photo||request.still||(!request.exposure.empty()&&plan.streams.empty())){
        auto& batch=active->plan.batches.front();
        auto& p=active->plan.pipelines[batch.pipeline];
        ensure(batch.views.size()==2&&outputs::same(size,p.extent)&&(!request.still||p.needsDisplay),
               "Stereo capture requires a compatible producer pair");
        if(active->explicitPlan())for(uint32_t lane=0;lane<batch.views.size();++lane)
            ensure(p.views[batch.views[lane]].index==lane,
                   "Stereo capture requires an ordered pair. Read the bound target for other mappings");
    }
    f.targetReads.clear();
    auto reserveTarget=[&](Buffer* destination){
        for(auto& other:frame)if(other.pending||&other==&f)
            ensure(std::ranges::none_of(other.targetReads,[&](const auto& previous){
                return previous.owner==destination||
                       (previous.allocation&&previous.allocation==destination->identity);
            }),"Output readback buffer still in use");
        f.targetReads.push_back({destination,destination->identity});
    };
    if(deliver&&request.replay.destination){
        reserveTarget(request.replay.destination);
        if(request.replay.depth)reserveTarget(request.replay.depth);
    }
    for(auto& read:request.outputs){
        ensure(read.target<active->sinks.size()&&read.destination&&
               (!request.offscreenSample||plan.targets[read.target].stream!=outputs::none),"Invalid output read");
        ensure(active->plan.targets[read.target].usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT,"Target is not readable");
        const auto adapter=active->sinks[read.target].adapter;
        ensure(adapter==outputs::none||f.outputs[adapter].image,"Cannot read an unavailable output");
        reserveTarget(read.destination);
        if(read.depth){
            ensure(bool(plan.targets[read.target].depth),"File target has no paired depth");
            reserveTarget(read.depth);
        }
    }
    OutputSet selected,integrated;
    auto demand=request.offscreenSample&&!plan.streams.empty()?outputs::Demand{}:plan.foreground;
    if(!plan.streams.empty()){
        for(const auto& read:request.outputs){
            const auto stream=plan.targets[read.target].stream;
            if(stream==outputs::none)continue;
            // A native read explicitly asks for this frame's producer. It
            // can compare a live image with a separate frozen ticket.
            selected.set(stream);
            demand|=plan.streams[stream].demand;
        }
        for(const auto& op:request.exposure){
            demand|=plan.streams.at(op.stream).demand;
            selected.set(op.stream);
        }
    }
    if(!prime&&request.offscreenSample){
        for(const auto& projection:active->compute.projections)
            ensure(!(plan.predicted&outputs::bit(plan.batches[projection.batch].pipeline)),
                   "Compute input requires a current XR prediction");
        ensure(!(demand&plan.predicted),"A file sample cannot use an unacquired XR prediction");
    }
    FrozenQueue::Record frozenFrame{frozen};
    f.serial=prime?0:number;
    if(!prime&&(!request.freeze.empty()||request.replay.source||request.replay.destination))
        frozenFrame.prepare(*this,f,s,request);
    prepared.ticket=preparedTicket=0;
    f.request=request;f.draws=0;f.readbackBytes=0;
    auto cmd=f.cmd;
    const auto started=vk.recordStart();
    STUDIO_VK(vkResetCommandPool(vk.dev,f.pool,0));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
    f.commands.begin(vk,cmd);
    if(f.times)f.clockLayout.reset(cmd,f.times,0,uint32_t(f.ticks.size()));
    auto stamp=[&](uint32_t i){
        if(f.times)f.clockLayout.stamp(cmd,f.times,i,i?VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT:VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT);
    };
    auto* geometry=prime?nullptr:active->compute.execution.get();
    f.computed=geometry!=nullptr;
    const auto priorUploads=geometry?geometry->stats().uploadBytes:0;
    const auto priorCopies=geometry&&traceGraph?geometry->stats().copiedBytes:0;
    struct Rollback {
        gpu::compute::Execution* execution;
        ~Rollback(){if(execution)execution->cancel();}
    } rollback{geometry};
    #include "graph/Frame.inl"
    // The declaration can allocate or grow a destination. Pin that allocation
    // identity as well as the original wrapper until this slot retires.
    for(auto& read:f.targetReads)read.allocation=read.owner->identity;
    STUDIO_VK(vkEndCommandBuffer(cmd));
    QueueBatch batch{.source=prime?"prime":"render",.command=cmd,.graph=&g,
                     .recordStart=started,.version=s.version,.slot=slot};
    if(!prime){
        batch.binaryWaits=f.waits;
        batch.binarySignals=f.signals;
    }
    struct Handoff {
        Impl* owner;
        Frame& frame;
        ~Handoff(){if(owner)owner->presentOutputs(frame,false);}
    } handoff{nullptr,f};
    STUDIO_VK(vk.submit(batch,f.point));
    // The command now owns every input until the returned point retires.
    // Transfer leases before any bookkeeping capable of throwing.
    if(!prime){
        if(geometry)active->compute.records.committed(slot);
        f.simulation=std::move(s.simulation);
        f.previous=std::move(s.previous);
        f.historyBytes=active->historyBytes;
        f.pending=true;
        rollback.execution=nullptr;
        ++number;
        acquiredSlot=outputs::none;filesOnly=false;
        for(size_t i=0;i<adapters.size();++i){
            auto& a=adapters[i];
            a.held=false;
            if(!f.outputs[i].image)continue;
            a.last=f.point;
            if(a.ops&&a.ops->submitted)a.ops->submitted(a.owner,{f.point,s.version,slot});
        }
        handoff.owner=this;
    }
    g.submitted(graphGeneration);
    if(prime)return;
    if(geometry)geometry->submitted(f.point);
    if(!request.freeze.empty()||request.replay.source)frozenFrame.submitted(f,consumers,request.freeze.size());
    if(recording.delayed()&&!f.delayedRead)frozen.cursor=recording.retryStream()+1;
    f.delayedEncoder=recording.delayed()&&f.delayedRead;
    f.consumer=recording.active()||request.photo||!f.delayedWrites.empty()||f.delayedRead;
    recording.submitted(f.delayedRead);
    f.deferred={frozen.stats.reserved,0,frozen.stats.live,0,0,0,frozenFrame.paused,
                autoShutter&&f.delayedWrites.size()+frozenFrame.joined!=request.freeze.size()};
    if(f.deferred.rejected)for(auto& ask:request.freeze)if(!ask.result){
        const auto& target=plan.targets[ask.target];
        frozen.refuse(consumers[target.stream].queue,request,target);
    }
    if(geometry){
        const auto& stats=geometry->stats();
        f.uploadBytes+=stats.uploadBytes-priorUploads;
        if(traceGraph)std::printf("gpu_geometry frame=%llu uploads=%llu peak_bytes=%llu readback_bytes=%llu copied_bytes=%llu\n",
            static_cast<unsigned long long>(f.serial),static_cast<unsigned long long>(stats.uploadBytes-priorUploads),
            static_cast<unsigned long long>(stats.peakBytes),static_cast<unsigned long long>(stats.readbackBytes),
            static_cast<unsigned long long>(stats.copiedBytes-priorCopies));
    }
    if(traceGraph){
        auto& r=f.routes;
        if(geometry&&!active->compute.records.empty())active->compute.records.observe(s.slot,
            [&](uint32_t source,resources::Version v,resources::Rows rows,int64_t time,uint32_t upload,
                StudioSharedSlice slice,bridge::SharedInputs::State state){
                std::printf("gpu_records frame=%llu channel=%u world=%llu generation=%llu sequence=%llu "
                            "sample_ns=%lld count=%u stride=%u upload=%u reserved=%llu "
                            "slot=%u ready=%llu offset=%u state=%u\n",
                            (unsigned long long)f.serial,source,(unsigned long long)v.world,
                            (unsigned long long)v.generation,(unsigned long long)v.sequence,
                            (long long)time,rows.count,rows.strideBytes,upload,
                            (unsigned long long)active->compute.records.reserved,slice.slot,
                            (unsigned long long)slice.ready,slice.firstByte,unsigned(state));
            });
        if(!f.delayedWrites.empty()||f.delayedRead||frozenFrame.paused||autoShutter){
            auto read=f.delayedRead;
            auto writes=f.delayedWrites.size();
            std::printf("gpu_frozen frame=%llu capture=%u copy_bytes=%llu source=%llu begin=%u end=%u "
                        "budget_us=%u paused=%u pending=%u held_bytes=%llu\n",
                        (unsigned long long)f.serial,unsigned(writes),(unsigned long long)f.snapshotBytes(),
                        (unsigned long long)(read?read->info.frame:UINT64_MAX),
                        unsigned(read?read->executing:FrozenStage::Complete),
                        unsigned(read?read->info.next:FrozenStage::Complete),read?read->limitUs:0,
                        unsigned(frozenFrame.paused),frozen.stats.live,(unsigned long long)frozen.stats.reserved);
        }
        auto u=[](uint64_t x){return static_cast<unsigned long long>(x);};
        std::printf("gpu_outputs frame=%llu pipelines=%zu views=%u batches=%u submissions=1 draws=%u "
                    "passes=%llu output_draws=%llu aliases=%llu copies=%llu blits=%llu clears=%llu "
                    "copy_bytes=%llu blit_in=%llu blit_out=%llu clear_bytes=%llu read_bytes=%llu upload_bytes=%llu\n",
            u(f.serial),active->plan.pipelines.size(),f.views,f.batches,f.draws,
            u(r.drawPasses),u(r.draws),u(r.aliases),u(r.copies),u(r.blits),u(r.clears),u(r.copyBytes),
            u(r.blitInputBytes),u(r.blitOutputBytes),u(r.clearBytes),u(f.readbackBytes),u(f.uploadBytes));
    }
    f.request.outputs={};f.request.freeze={};f.request.replay={};
    if(!request.offscreenSample){
        for(auto& b:active->batches)if(b.display[0].handle){b.next^=1;b.historyMask=b.lanes();}
        invalidate=false;
    }else if(s.resetHistory)invalidate=true;
    handoff.owner=nullptr;
    presentOutputs(f,true);
}
void SceneRenderer::Impl::retire(Frame& f){
    if(!f.pending)return;
    STUDIO_VK(vk.wait(f.point,UINT64_MAX));
    complete(f);
}
void SceneRenderer::Impl::progress(){
    // A single successful host wait covers the prefix on the renderer's
    // timeline. Never pull an offline writer or a shutter integration forward.
    std::array<Frame*,Frames> pending{};
    size_t count=0;
    for(auto& f:frame)if(f.pending){
        if(f.request.still||f.request.desktop||!f.request.exposure.empty())return;
        pending[count++]=&f;
    }
    std::ranges::sort(std::span(pending).first(count),{},&Frame::serial);
    while(count&&!pending[count-1]->consumer)--count;
    if(!count)return;
    ++polls;
    const auto ready=vk.wait(pending[count-1]->point,0);
    if(ready==VK_TIMEOUT){++notReady;return;}
    checkResult(ready,"Capture completion");
    for(size_t i=0;i<count;++i){
        complete(*pending[i]);
        ++earlyFrames;
    }
}
void SceneRenderer::Impl::complete(Frame& f){
    f.pending=false;
    if(changingSkin&&f.point.timeline==changingSkin->point.timeline&&f.point.value>=changingSkin->point.value){
        reservation.complete(changingSkin->point);
        changingSkin.reset();
    }
    const uint32_t computeCount=uint32_t(f.computed);
    if(f.computed){
        auto& layer=f.previousCompute?*f.previousCompute:active->compute;
        ensure(layer.execution->retire(uint32_t(&f-frame.data())),"Compute completion mismatch");
        f.previousCompute.reset();
        f.computed=false;
    }
    if(f.previousSampler)f.previousSampler.reset();
    const uint32_t blend=f.sampled?1u:0u;
    f.simulation.reset();f.previous.reset();f.targetReads.clear();
    const uint64_t frozenBytes=f.snapshotBytes();
    const bool replayed=f.delayedRead!=nullptr;
    const bool discard=f.delayedEncoder&&f.delayedRead->info.phase==FrozenPhase::Cancelling;
    if(f.consumer)for(uint32_t i=0;i<consumers.size();++i){
        auto& q=consumers[i].queue;
        if(q.stats().pending)q.retire(uint32_t(&f-frame.data()),f.serial,f.request.version,
                                     discard&&f.replayStream==i);
    }
    timings={};timings.frame=f.serial;timings.draws=f.draws;timings.filterDraws=f.filterDraws;
    timings.attachmentBytes=active->ownedBytes;timings.overlapBytes=active->peakBytes;
    timings.remappedBytes=f.historyBytes;
    timings.phases=uint32_t(f.ranges.size());
    timings.frozenBytes=frozenBytes;
    timings.deferred=f.deferred;
    if(auto* job=f.delayedRead){
        timings.deferred.version=job->info.version;
        timings.deferred.first=uint32_t(job->executing);
        timings.deferred.next=uint32_t(job->info.next);
        timings.deferred.limitUs=job->limitUs;
    }
    if(frozenBytes)timings.frozenCopy=-1;
    if(replayed)timings.frozenRaster=-1;
    timings.routes=f.routes;timings.batches=f.batches;timings.views=f.views;
    timings.uploadBytes=f.uploadBytes;timings.readbackBytes=f.readbackBytes;
    if(blend)timings.interpolation=-1;
    if(computeCount)timings.userCompute=-1;
    if(f.times){
        auto& ns=f.ticks;
        const uint32_t skin=1+blend+computeCount,shadow=skin+1;
        const uint32_t styled=f.ranges.empty()?shadow:f.ranges.back().post,frozen=styled+uint32_t(bool(frozenBytes));
        const uint32_t redrawn=frozen+uint32_t(replayed),exposed=redrawn+uint32_t(!f.request.exposure.empty());
        const uint32_t copied=exposed+1,shown=copied+1,count=shown+1;
        STUDIO_VK(f.clockLayout.read(vk.dev,f.times,0,std::span(ns).first(count),f.queryStorage));
        vk.traceTicks(f.point,ns[0],ns[shown]);
        auto span=[&](uint32_t a,uint32_t b){
            auto mask=UINT64_MAX>>(64-vk.timestampBits);
            return double((ns[b]-ns[a])&mask)*vk.props.limits.timestampPeriod/1e6;
        };
        if(blend)timings.interpolation=span(0,blend);
        if(computeCount)timings.userCompute=span(blend,blend+1);
        timings.rawTicks={ns[0],ns[skin],ns[shadow]};
        timings.endTicks=ns[shown];
        timings.timestampBits=vk.timestampBits;
        timings.periodNs=vk.props.limits.timestampPeriod;
        timings.calibrated=vk.calibratedClock!=CalibratedClock::None;
        timings.separateProducer=vk.producerQueue()!=vk.queue;
        timings.total=span(0,shown);timings.skin=span(0,skin)-timings.userCompute;timings.shadow=span(skin,shadow);
        auto prior=shadow;
        timings.scene=timings.filter=timings.post=0;
        for(auto& range:f.ranges){
            timings.scene+=span(prior,range.scene);
            timings.filter+=span(range.scene,range.filtered);
            timings.post+=span(range.filtered,range.post);
            prior=range.post;
        }
        timings.copy=span(exposed,copied);timings.display=span(copied,shown);
        if(frozenBytes)timings.frozenCopy=span(styled,frozen);
        if(replayed)timings.frozenRaster=span(frozen,redrawn);
        if(exposed!=redrawn)timings.exposure=span(redrawn,exposed);
    }
    if(auto* job=f.delayedRead;job&&job->limitUs)
        consumers.at(f.replayStream).allowance.charge(job->info,job->executing,job->limitUs,f.serial,timings.frozenRaster,frozen.stats);
    if(traceGraph&&(f.delayedRead||!f.delayedWrites.empty()))
        std::printf("gpu_frozen_retire frame=%llu copy_ms=%.6f replay_ms=%.6f resume=%llu\n",
                    (unsigned long long)f.serial,timings.frozenCopy,timings.frozenRaster,
                    (unsigned long long)(f.delayedRead?consumers.at(f.replayStream).allowance.resume:0));
    frozen.finish(f.delayedRead);
    for(auto& job:f.delayedWrites)frozen.finish(job);
    f.delayedWrites.clear();
    if(onRetire)onRetire(timings);
    const auto& r=f.request;
    const size_t pix=size_t(size.width)*size.height;
    // Retire only completions in this submission, even after a shorter
    // batch, a discarded recording or a depth configuration change.
    if(!r.exposure.empty()){
        size_t index=0;
        for(const auto& action:r.exposure)if(action.complete){
            auto* writer=consumers.at(action.stream).writer;
            ensure(writer,"No encoder for a completed exposure");
            f.exposures.at(index++).submit(*writer,*action.complete);
        }
    }
    auto* captures=consumers.front().writer;
    if(r.photo&&captures){
        CaptureFrame shot{};shot.width=size.width;shot.height=size.height;shot.version=r.version;
        shot.id=r.id;shot.timeSeconds=r.seconds;shot.outputs=r.options;shot.timing=r.timing;
        if(r.depth)shot.vulkanDepth={{},f.nearPlane,f.farPlane};
        auto result=CaptureRing::retire(*captures,shot,std::move(f.readback));
        if(result==CaptureResult::Invalid||result==CaptureResult::Closed)
            std::fprintf(stderr,"Capture rejected: %s\n",captures->stats().lastError.c_str());
    }
    if(r.still){
        f.readDisplay.invalidate(0,pix*8);auto* p=static_cast<uint8_t*>(f.readDisplay.mapped);
        // One display readback can feed both a sequence and a named still.
        // Publish through the no-replace queue in a shared capture so an
        // accidental name collision cannot overwrite another sequence frame.
        if(!r.sequenceFile.empty()){
            auto enqueue=[&](const fs::path& file){
                if(!shots.submit(file,size.width,size.height,{p,pix*8},2))
                    throw std::runtime_error("Offline sequence dropped an image");
            };
            enqueue(r.sequenceFile);
            if(!r.stillFile.empty()&&r.stillFile.lexically_normal()!=r.sequenceFile.lexically_normal())
                enqueue(r.stillFile);
        }else{
            auto right=r.stillFile;right.replace_filename(right.stem().wstring()+L"-right.png");
            png(r.stillFile,size.width,size.height,p);png(right,size.width,size.height,p+pix*4);
        }
    }
    if(r.desktop){
        const auto n=size_t(f.desktopSize.width)*f.desktopSize.height;
        f.readDesktop.invalidate(0,n*4);auto* p=static_cast<uint8_t*>(f.readDesktop.mapped);
        std::vector<uint8_t> rgba(p,p+4*n);
        if(f.bgra)for(size_t i=0;i<n;i++)std::swap(rgba[4*i],rgba[4*i+2]);
        png(r.desktopFile,f.desktopSize.width,f.desktopSize.height,rgba.data());
    }
}
void SceneRenderer::Impl::drain(){
    preparedTicket=0;
    std::array<Frame*,Frames> in{};
    for(size_t i=0;i<Frames;i++)in[i]=&frame[i];
    std::ranges::sort(in,{},&Frame::serial);
    for(auto* f:in){
        if(f->pending)retire(*f);
        else if(f->point)STUDIO_VK(vk.wait(f->point,UINT64_MAX));
    }
    retireSkin();
    shots.flush();
}
SceneRenderer::SceneRenderer(Device& vk,VkExtent2D size,uint32_t shadows,fs::path nativeShaders)
    :impl(std::make_unique<Impl>(vk,size,shadows,std::move(nativeShaders))){impl->init();}
SceneRenderer::~SceneRenderer(){
    impl->reservation.shutdown();
    auto& vk=impl->vk;
    auto result=impl->abandonOutputs();
    for(auto& a:impl->adapters)if(a.ops&&a.ops->finish){
        auto status=a.ops->finish(a.owner,true);
        if(result==VK_SUCCESS)result=status;
    }
    if(result==VK_SUCCESS)for(auto& f:impl->frame)if(f.point){
        result=vk.finish(f.point);
        if(result!=VK_SUCCESS)break;
    }
    if(result==VK_SUCCESS&&impl->changingSkin)result=vk.finish(impl->changingSkin->point);
    // Keep command pools, descriptors, images, and all physics read leases
    // together. Do not submit or touch host endpoints on deferred release.
    if(!gpu::terminal(result))
        gpu::retain(vk.failedSubmissions,impl,result);
}
bool SceneRenderer::reserveCast(CastView cast,Jobs& jobs,uint64_t revision){
    return impl->reservation.prepare(impl->vk,jobs,revision,cast,impl->frame.front().skinned.bytes);
}
void SceneRenderer::releaseCast(Jobs& jobs)noexcept{
    impl->reservation.finish(jobs);
}
void SceneRenderer::load(CastView c,const Scene& config,Jobs& jobs,AssetUpdate change,std::span<const uint32_t> pressureMask){
    impl->load(c,config,jobs,change,pressureMask);
}
void SceneRenderer::prepareShaders(const fs::path& spv,const GraphPlan& graph,const fs::path& pressureFolder){
    impl->build(spv,graph,pressureFolder);
}
bool SceneRenderer::updateConstants(const GraphPlan& graph){
    ensure(!impl->preparedTicket,"Cannot change compute parameters during preparation");
    auto& set=impl->active;
    if(impl->pending||!set||!set->compute.execution||!set->graph.compute||!graph.compute)return false;
    if(!set->compute.execution->constants(*set->graph.compute,*graph.compute))return false;
    set->graph.compute=graph.compute;
    return true;
}
void SceneRenderer::finishShaders(bool apply){
    if(!apply){impl->pending.reset();return;}
    // Switching back to synchronous capture must not overtake previously
    // accepted exposures. A compatible edit leaves the existing queue live.
    if(impl->frozen.managed&&impl->pending&&impl->pending->plan.frozen!=impl->active->plan.frozen)
        finishCapture();
    impl->activate();
}
void SceneRenderer::resize(VkExtent2D extent){
    ensure(extent.width&&extent.height&&extent.width<=8192&&extent.height<=8192,"Invalid render extent");
    impl->drain();
    const auto old=impl->size;
    impl->size=extent;
    if(auto* set=impl->active.get()){
        try{
            impl->build(set->root,set->graph,set->pressure);
            impl->activate();
        }catch(...){impl->size=old;impl->pending.reset();throw;}
    }
    for(auto& stream:impl->consumers)stream.ring.reset();
    for(auto& f:impl->frame)f.readDisplay.clear();
    if(impl->reserveReadback)prepareCapture(impl->reserveDepth);
}
void SceneRenderer::resetHistory(){impl->preparedTicket=0;impl->invalidate=true;}
bool SceneRenderer::begin(uint32_t slot,Destination destination){
    impl->preparedTicket=0;
    checkResult(impl->vk.failedSubmissions.status(),"SceneRenderer device");
    if(impl->managed||impl->filesOnly)STUDIO_VK(impl->abandonOutputs());
    auto& f=impl->frame.at(slot);impl->retire(f);
    if(impl->pollCapture)impl->progress();
    if(impl->consumers.front().writer)for(auto& stream:impl->consumers)
        if(stream.queue.busy())stream.queue.advance(*stream.writer,impl->number);
    if(destination==Destination::FilesOnly){
        ensure(bool(impl->active),"Configure file routes before sampling");
        impl->acquiredSlot=slot;
        impl->filesOnly=true;
        return true;
    }
    return impl->beginOutputs(slot);
}
void SceneRenderer::setInputs(std::span<const resources::RecordSource> sources){
    ensure(!impl->pending&&!impl->active,"Declare record sources before preparing shaders");
    impl->records.install(impl->sources.catalog,sources);
}
bridge::PrepareInputs SceneRenderer::prepareInputs()const{return impl->records.prepare();}
std::span<const uint32_t> SceneRenderer::requestedInputs()const noexcept{
    if(!impl->active)return {};
    return impl->active->compute.records.requested;
}
SceneRenderer::Prepared SceneRenderer::prepare(uint32_t slot,CastView c,const DrawState& s,std::span<const AcquiredOutput> acquired,
                                     const resources::Records& records){
    return impl->prepare(slot,c,s,false,acquired,records);
}
void SceneRenderer::draw(Prepared&& prepared,const Viewport& viewport,const ReadRequest& request){
    const auto& plan=impl->active->plan;
    const bool scheduled=plan.frozen!=0&&request.photo;
    if(plan.frozen!=0)
        ensure(request.freeze.empty()&&!request.replay.source&&!request.replay.destination&&!request.replay.depth,
               "A scheduled encoder owns its camera queue");
    if(!scheduled&&!impl->frozen.managed){
        impl->draw(std::move(prepared),viewport,request);
        return;
    }
    ensure(impl->consumers.front().writer,"No active destination for a scheduled camera");
    FrozenQueue::Scheduled capture;
    const auto& frame=capture.plan(impl->frozen,plan,impl->consumers,impl->number,request);
    impl->draw(std::move(prepared),viewport,frame);
}
void SceneRenderer::draw(uint32_t slot,CastView c,const DrawState& s,const Viewport& viewport,
                    const ReadRequest& request){
    draw(prepare(slot,c,s),viewport,request);
}
void SceneRenderer::Impl::flush(){
    drain();
    for(auto& c:consumers)if(c.writer&&c.queue.busy())
        c.queue.advance(*c.writer,number?number-1:0,true);
    ensure(!queued(),"Encoder still owns unretired frame slots");
}
void SceneRenderer::flush(){impl->flush();}
void SceneRenderer::finishCapture(){
    // This is the end-of-take barrier, never part of a live presentation.
    // Keep camera retirement independent of simulation steps and display
    // leases. The same frame graph runs only the outstanding camera stages.
    auto& app=*impl;
    if(!app.frozen.managed)return;
    ensure(!app.preparedTicket&&app.consumers.front().writer,"Finish a prepared frame before camera drain");
    if(app.queued()||std::ranges::any_of(app.frame,&Frame::pending))flush();
    struct RestorePause {
        Impl& app;
        ~RestorePause(){for(auto& c:app.consumers)c.queue.pause(c.paused);}
    } restore{app};
    for(auto& c:app.consumers)c.queue.pause(false);
    auto& frame=app.frame.front();
    auto& stats=app.frozen.stats;
    auto& graph=app.scheduler;
    const auto serial=app.number?app.number-1:0;
    while(auto* job=app.frozen.oldest()){
        ensure(job->info.phase==FrozenPhase::Ready,"Unretired camera during drain");
        ReadRequest source;source.id=job->info.id;source.version=job->info.version;
        source.replay.source=job->ticket;
        auto& stream=app.consumers.at(job->info.stream);
        DeferredOutput::Record writer(stream.queue,stream.ring,*stream.writer,app.vk,
                                      0,serial,nullptr,outputs::none,source,&job->info);
        if(!writer.read().destination){
            // A realtime writer that remains full at the explicit end of a
            // take cannot postpone to another display. Report the gap now.
            job->reportMissing(*stream.writer);
            ++stats.undelivered;
            if(!job->remove(job->info.stream))app.frozen.release(job);
            else if(job->info.next==FrozenStage::Readback)app.frozen.trim(*job);
            continue;
        }
        FrozenQueue::Record record{app.frozen};
        record.replay=job;record.end=FrozenStage::Complete;
        frame.serial=serial;frame.draws=0;frame.readbackBytes=0;
        const auto started=app.vk.recordStart();
        auto cmd=frame.cmd;
        STUDIO_VK(vkResetCommandPool(app.vk.dev,frame.pool,0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
        frame.commands.begin(app.vk,cmd);
        if(frame.times){
            frame.clockLayout.reset(cmd,frame.times,0,2);
            frame.clockLayout.stamp(cmd,frame.times,0,VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT);
        }
        graph.reset();app.bindings.clear();
        if(job->info.next!=FrozenStage::Readback)job->assets(app,{});
        job->render(app,frame,writer.read().destination,writer.read().depth,record.end);
        graph.compile();
        const auto generation=graph.record(cmd);
        if(frame.times)frame.clockLayout.stamp(cmd,frame.times,1,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
        STUDIO_VK(vkEndCommandBuffer(cmd));
        STUDIO_VK(app.vk.submit({.source="capture",.command=cmd,.graph=&graph,.recordStart=started,
                                  .version=source.version,.slot=0},frame.point));
        graph.submitted(generation);
        record.submitted(frame,app.consumers,0,true);
        writer.submitted(&job->current.following);
        ++stats.tailSubmissions;
        stats.tailDraws+=frame.draws;
        stats.tailReadbackBytes+=frame.readbackBytes;
        STUDIO_VK(app.vk.wait(frame.point,UINT64_MAX));
        if(frame.times){
            uint64_t ns[2]{};
            STUDIO_VK(frame.clockLayout.read(app.vk.dev,frame.times,0,ns,frame.queryStorage));
            app.vk.traceTicks(frame.point,ns[0],ns[1]);
            const auto mask=UINT64_MAX>>(64-app.vk.timestampBits);
            stats.tailGpuUs+=uint64_t(std::ceil(double((ns[1]-ns[0])&mask)*app.vk.props.limits.timestampPeriod/1e3));
        }
        stream.queue.retire(0,serial,source.version);
        app.frozen.finish(frame.delayedRead);
        stream.queue.advance(*stream.writer,serial,true);
    }
    ensure(!app.frozen.managed&&!app.queued(),"Undelivered camera tasks");
}
void SceneRenderer::prepareExposure(const fs::path& folder,bool depth){
    impl->drain();
    std::vector<std::unique_ptr<ExposurePass>> prepared;
    auto streams=captureStreams();
    for(uint32_t i=0;i<impl->consumers.size();++i){
        const auto shape=captureShape(depth,i);
        ensure(streams.empty()||streams[i].frozen==outputs::none,
               "An integrated exposure requires a current source");
        auto& pass=prepared.emplace_back(std::make_unique<ExposurePass>(impl->vk));
        pass->init(impl->pipelines,folder,{shape.width,shape.height},shape.depth,shape.layers);
    }
    for(size_t i=0;i<prepared.size();++i)impl->consumers[i].exposure=std::move(prepared[i]);
}
void SceneRenderer::updateSampling(const GraphPlan& graph){
    auto& set=impl->active;
    ensure(set&&!impl->pending&&!impl->preparedTicket,"Cannot replace sampling plan during reconfiguration");
    auto incoming=graph.sampling?std::make_shared<bridge::SamplePass>(impl->vk,Frames,graph.sampling):nullptr;
    for(auto& f:impl->frame)if(f.pending&&f.sampled&&!f.previousSampler)
        f.previousSampler=set->sampler;
    set->sampler=std::move(incoming);
    set->graph.sampling=graph.sampling;
    for(auto& batch:set->batches)batch.historyMask=0;
}
void SceneRenderer::prepareFrames(CastView cast,const Scene& scene,const GraphPlan& plan){
    // Prime per-frame Vulkan command buffers and pipelines. This pass does
    // not evaluate the program or simulation. Do not advance display history.
    DrawState draw{&scene,scene.camera.views(float(impl->size.width)/impl->size.height),&plan,{},0,0,0,true};
    for(uint32_t i=0;i<Frames;++i)impl->draw(impl->prepare(i,cast,draw,true),{},{},true);
    STUDIO_VK(impl->vk.wait(impl->frame[Frames-1].point,UINT64_MAX));
}
void SceneRenderer::prepareCapture(bool depth){
    impl->drain();
    impl->reserveReadback=true;impl->reserveDepth=depth;
    for(uint32_t i=0;i<impl->consumers.size();++i){
        const auto shape=captureShape(depth,i);
        impl->consumers[i].ring.warmup(impl->vk,{shape.width,shape.height},shape.depth,shape.layers);
    }
}
void SceneRenderer::snapshotBudget(uint32_t capacity,uint64_t bytes){
    auto& queue=impl->frozen;
    ensure(!queue.stats.live&&bool(bytes)==bool(capacity),"Invalid camera budget or live snapshots");
    queue.slots.resize(capacity);
    for(auto& c:impl->consumers)c.allowance={};
    queue.stats.capacity=capacity;queue.stats.limit=bytes;
}
FrozenBudget SceneRenderer::snapshotBudget()const noexcept{return impl->frozen.stats;}
std::optional<FrozenInfo> SceneRenderer::snapshot(FrozenTicket ticket)const noexcept{
    if(auto* job=impl->frozen.find(ticket))return job->info;
    return {};
}
bool SceneRenderer::cancelSnapshot(FrozenTicket ticket){return impl->frozen.cancel(ticket);}
void SceneRenderer::setCaptures(std::span<Capture* const> writers,bool realtime){
    ensure(writers.empty()||writers.size()==impl->consumers.size(),"Expected one writer per local target");
    for(size_t i=0;i<writers.size();++i)
        ensure(writers[i]&&std::ranges::find(writers.first(i),writers[i])==writers.first(i).end(),
               "Missing or duplicated output writer");
    flush();finishCapture();
    for(size_t i=0;i<impl->consumers.size();++i)
        impl->consumers[i].writer=writers.empty()?nullptr:writers[i];
    impl->pollCapture=!writers.empty()&&realtime;
}
std::span<const gpu::outputs::Stream> SceneRenderer::captureStreams()const noexcept{
    if(!impl->active)return {};
    return impl->active->plan.streams;
}
std::string_view SceneRenderer::captureName(uint32_t index)const{
    if(captureStreams().empty()&&!index)return "stereo";
    const auto& plan=impl->active->plan;
    return plan.targets.at(plan.streams.at(index).target).name;
}
CaptureWarmup SceneRenderer::captureShape(bool depth,uint32_t index)const{
    if(!captureStreams().empty()){
        auto& plan=impl->active->plan;
        const auto& target=plan.targets.at(plan.streams.at(index).target);
        ensure(!depth||target.depth,"A local color encoder has no bound depth plane");
        return {target.extent.width,target.extent.height,target.layers,bool(target.depth)};
    }
    ensure(!index,"Unknown capture stream");
    return {impl->size.width,impl->size.height,2,depth};
}
void SceneRenderer::pauseOutput(bool paused,uint32_t index){
    auto& c=impl->consumers.at(index);
    c.queue.pause(paused);c.paused=paused;
}
bool SceneRenderer::cancelOutput(uint64_t version,uint32_t index){
    auto& c=impl->consumers.at(index);
    return impl->frozen.cancelVersion(version,c.queue,index)||c.queue.cancel(version);
}
OutputQueueStats SceneRenderer::outputStats(uint32_t index)const{
    auto stats=impl->consumers.at(index).queue.stats();
    stats.polls=impl->polls;stats.notReady=impl->notReady;stats.earlyFrames=impl->earlyFrames;
    return stats;
}
void SceneRenderer::setTimingSink(std::function<void(const RenderTiming&)> sink){impl->onRetire=std::move(sink);}
RenderTiming SceneRenderer::lastTiming()const{return impl->timings;}
VkExtent2D SceneRenderer::extent()const{return impl->size;}
uint32_t SceneRenderer::vertexCount()const{return impl->vertices;}
} // namespace studio
