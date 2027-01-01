#pragma once
#include "Plan.hpp"

namespace studio::render {
// Upload tightly packed complete chains or resident mip suffixes to a reflected sampled-image
// port. The caller owns the graph and its queue submission. Independent
// streams may record into the same graph and share one completion point.
class TextureStream final {
    struct State;
    std::unique_ptr<State> state_;
public:
    // Check the reflected port and tightly packed mip layout before creating
    // a device. The actual allocation also enforces that device's limits.
    struct Layout {
        uint64_t bytes{};
        VkImageViewType view{};
        bool subviews{};
        bool operator==(const Layout&)const=default;
    };
    static Layout layout(const Plan&,std::string_view port,uint32_t firstMip=0);
    TextureStream(Device&,const Plan&,std::string_view port,uint32_t slots=3,uint64_t budgetBytes=UINT64_MAX);
    ~TextureStream();
    TextureStream(const TextureStream&)=delete;
    TextureStream& operator=(const TextureStream&)=delete;

    // Bytes in level order, with all layers of one mip contiguous.
    uint64_t bytes(uint32_t firstMip=0)const;
    // Device allocation requirements of one page, including mip staging.
    // Excludes allocator block slack and unrelated device allocations.
    uint64_t required(uint32_t firstMip=0)const;
    // Release finer levels superseded by the published tail, never a
    // pinned reader or outstanding upload. Returns freed bytes.
    uint64_t reclaim();
    // A version is strictly newer than any prior successful publication.
    // False means no version fits until readers/uploads retire.
    // A single version larger than the whole budget is an admission error.
    bool record(gpu::Graph&,uint64_t version,std::span<const std::byte>,uint32_t firstMip=0);
    // The point must identify the command buffer that recorded this graph.
    // Keep the returned Input for reuse until a replacement is available.
    Input publish(gpu::TimelinePoint);
    // Discard an entire unsubmitted graph. Cancel every participating stream.
    void cancel(gpu::Graph&);
    gpu::ResourceStats costs()const;
};

// Logical descriptor addresses outlive changes to the physical texture
// pool. Only the index goes to the shader. The owner and generation are
// validated by the host on every lookup and release.
struct TextureIndex {
    uint32_t index{};
    uint64_t owner{},generation{};
    bool operator==(const TextureIndex&)const=default;
};
class TextureSlots final {
    struct State;
    std::unique_ptr<State> state_;
public:
    // A table of distinct external ports in a retained renderer pass.
    TextureSlots(const Plan&,std::string_view step,uint32_t binding);
    ~TextureSlots();
    TextureSlots(const TextureSlots&)=delete;
    TextureSlots& operator=(const TextureSlots&)=delete;
    uint32_t size()const;
    // A released index cannot be reused while a snapshot or submitted
    // reader holds it. Busy indices return nullopt, without waiting.
    std::optional<TextureIndex> publish(uint32_t index,Input);
    Input get(TextureIndex)const;
    void release(TextureIndex);
};
} // namespace studio::render
