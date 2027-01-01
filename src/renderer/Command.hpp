#pragma once
#include "Plan.hpp"
#include "gpu/Dispatch.hpp"

#include <array>
namespace studio {struct Buffer;}
namespace studio::render {
// A host that already owns a GPU graph may record into its current command
// buffer. These programs use the same reflected stages and pipeline cache as
// Plan. The host supplies attachments, ranges and graph dependencies per use.
struct RasterState {
    std::optional<wire::RenderStream> stream;
    VkFormat color{},depth{};
    uint32_t mask{};
    VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    wire::RenderCompare compare{wire::RenderCompare::Less};
    bool depthWrite{true};
    std::optional<wire::RenderDepthBias> bias;
    wire::RenderTopology topology{};
    wire::RenderCull cull{};
    wire::RenderBlend blend{};
};
class Kernel;
using KernelRef=std::shared_ptr<const Kernel>;
class Kernel {
public:
    static KernelRef graphics(PipelineCache&,const std::filesystem::path& document,
                              wire::RenderShader vertex,wire::RenderShader fragment,RasterState={});
    static KernelRef compute(PipelineCache&,const std::filesystem::path& document,wire::RenderShader);
    uint32_t constantBytes()const;
    uint32_t streamStride()const;
    std::array<uint32_t,3> localSize()const;
    ~Kernel();
private:
    friend class Recorder;
    struct Data;
    explicit Kernel(std::unique_ptr<Data>);
    static KernelRef make(PipelineCache&,const std::filesystem::path&,wire::RenderStep&&,const RasterState&);
    std::unique_ptr<Data> data_;
};

// Index by the binding in the reflected template. Identity is a resource
// lifetime, independent of its Vk handle. A zero identity forces a rewrite.
struct Parameter {
    VkDescriptorBufferInfo bytes{};
    VkImageView view{};
    VkImageViewType type{};
    VkFormat format{};
    VkSampleCountFlagBits samples{};
    uint64_t identity{};
    static Parameter buffer(const Buffer&);
    static Parameter buffer(gpu::BufferView);
    static Parameter buffer(VkDescriptorBufferInfo,uint64_t identity=0);
    static Parameter image(const Image&,VkImageViewType,uint64_t identity=0);
    static Parameter image(VkImageView,VkImageViewType,VkFormat,VkSampleCountFlagBits,uint64_t identity=0);
};

struct Rendering {
    VkExtent2D extent{};
    uint32_t mask{};
    std::span<const VkRenderingAttachmentInfo> colors{};
    const VkRenderingAttachmentInfo* depth{};
    void begin(VkCommandBuffer,std::optional<VkRect2D> area={})const;
    static void viewport(VkCommandBuffer,VkRect2D);
    static void viewport(VkCommandBuffer,const VkViewport&,VkRect2D);
    static void end(VkCommandBuffer cmd){vkCmdEndRendering(cmd);}
    static VkRenderingAttachmentInfo attachment(VkImageView,bool depth,wire::RenderLoad,bool store);
    static void resolve(VkRenderingAttachmentInfo&,VkImageView,VkResolveModeFlagBits);
};

struct Draw {
    uint32_t count{},instances{1},first{},firstInstance{};
    int32_t base{};
    void record(VkCommandBuffer,bool indexed=false)const;
    static void vertices(VkCommandBuffer,VkBuffer,VkDeviceSize=0);
    static void indices(VkCommandBuffer,VkBuffer,VkDeviceSize=0);
};
using Dispatch=gpu::DispatchGroups;

// One per in-flight slot. Begin only after that slot retires. Distinct binds
// in one recording cannot overwrite descriptors already used by a draw.
class Recorder {
public:
    // Consecutive binds inside a single pass. Start a fresh sequence after
    // recording any external pipeline, descriptor or secondary commands.
    class Sequence {
        friend class Recorder;
        Recorder& owner;
        bool started{};
        explicit Sequence(Recorder& r):owner(r){}
    public:
        Sequence(const Sequence&)=delete;
        void bind(const KernelRef&,std::span<const Parameter>,std::span<const std::byte> constants={});
    };
    [[nodiscard]] Sequence sequence(){return Sequence(*this);}
    Recorder();
    ~Recorder();
    Recorder(Recorder&&)noexcept;
    Recorder& operator=(Recorder&&)noexcept;
    void begin(Device&,VkCommandBuffer);
    void reset();
    void bind(const KernelRef&,std::span<const Parameter>,std::span<const std::byte> constants={});
    void dispatch(const KernelRef&,std::span<const Parameter>,Dispatch,std::span<const std::byte> constants={});
    uint64_t descriptorWrites()const;
private:
    void record(const KernelRef&,std::span<const Parameter>,std::span<const std::byte>,bool consecutive);
    struct State;
    std::unique_ptr<State> state_;
};
}
