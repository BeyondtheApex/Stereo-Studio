#pragma once
#include "Pipeline.hpp"
#include "gpu/DrawFeatures.hpp"
#include <optional>
#include <vector>

namespace studio::gpu { class Resources; }

namespace studio::gpu::compute {

struct DrawLimits {
    std::uint32_t vertexCapacity{};
    std::uint32_t maxInstances{}; // Include application, buffer and multiview limits.
};

struct DrawBatch {
    std::uint32_t maximum=1; // Exact count unless count and checkedCount are both given.
    std::uint32_t stride{};  // Bytes in the source. Zero only for the default single draw.
    std::optional<Binding> count;        // One aligned uint in an initialized SSBO (Indirect).
    std::optional<Binding> checkedCount; // Separate 8-byte STORAGE|INDIRECT buffer (StorageWrite).
};

class DrawValidator final {
    Pipeline commands,indices;
    std::optional<Pipeline> checkCount,counted;
    VkPhysicalDeviceLimits limits;
    DrawFeatures features;
    friend class DrawGuard;
public:
    DrawValidator(VkDevice,const VkPhysicalDeviceLimits&,VkPipelineCache=VK_NULL_HANDLE);
    DrawValidator(VkDevice,const VkPhysicalDeviceLimits&,DrawFeatures,VkPipelineCache=VK_NULL_HANDLE);
};

// Replay needs the validated packet, never an old graph ID or the
// mutable command producer. Only DrawGuard and a graph copy can create one.
class DrawPacket {
    VkBuffer checked{},indexBuffer{},countBuffer{};
    VkDeviceSize indexOffset{},indexBytes{};
    std::uint32_t maximum{};
    friend class DrawGuard;
    friend class DrawCopies;
protected:
    std::uint32_t capacity()const noexcept{return maximum;}
public:
    explicit operator bool()const noexcept{return checked!=VK_NULL_HANDLE;}
    void record(VkCommandBuffer)const;
};

class DrawCommand final : public DrawPacket {
    std::uint64_t generation{};
    friend class DrawGuard;
    friend class DrawCopies;
public:
    Binding arguments{};              // Indirect, spans the checked command array
    std::optional<Binding> indices;    // Index, exact uint32 view
    Binding status{};                 // StorageRead, first command's status
    std::optional<Binding> count;      // Indirect, checked count only
    std::optional<Binding> countStatus;// StorageRead, 1 if the entire batch was rejected
    Binding statusFor(std::uint32_t command) const;
    template<class Emit> void reads(Emit&& emit) const {
        emit(arguments);
        if(indices)emit(*indices);
        if(count)emit(*count);
    }
};

// Recording-local relocation table. Keep one device copy of each disjoint
// window, including subranges shared by several checked indexed draws.
class DrawCopies final {
    struct Range {Binding from;Id to;};
    const Graph& graph;
    std::vector<Range> ranges;
public:
    explicit DrawCopies(const Graph& g):graph(g){}
    void copy(Resources&,Binding source,Id destination);
    BufferView resolve(Binding)const;
    DrawPacket retain(const DrawCommand&)const;
};

class DrawGuard final {
    struct Data;
    std::shared_ptr<const Data> state;
public:
    // The initialized SSBO source (Indirect) contains exactly
    // (maximum-1)*stride + 16 or 20 bytes at a 4-byte aligned offset.
    // Checked is a dedicated 24*maximum byte STORAGE_BUFFER|INDIRECT_BUFFER
    // slot (StorageWrite). Indices require INDEX_BUFFER and STORAGE_BUFFER,
    // with firstIndex relative to the supplied view. Primitive restart and
    // non-unit instance divisors are outside this interface.
    DrawGuard(const DrawValidator&,const Graph&,Binding source,Binding checked,
              DrawLimits,std::optional<Binding> indices={},DrawBatch batch={});
    // Rebind source, checked, [indices], [count, checkedCount] after reset.
    // Append draw.reads(...) to the consuming graphics task. Do not modify
    // the selected physical views between validation and consumption.
    DrawCommand add(Graph&,std::span<const Binding> fresh={}) const;
};
} // namespace studio::gpu::compute
