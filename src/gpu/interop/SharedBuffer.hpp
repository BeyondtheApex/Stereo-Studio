#pragma once
#include "contracts/generated/Outputs.hpp"
#include "gpu/graph/Graph.hpp"
#include "core/ResourceView.hpp"
#include <array>
#include <optional>

namespace studio::gpu::interop {

// The transport transfers three local NT references. They are never
// serialized in the scene or retained inside the resource graph.
struct Handles final {
    std::array<void*,3> values{}; // memory, available, consumed
    Handles()=default;
    Handles(Handles&& other)noexcept:values(std::exchange(other.values,{})){}
    Handles(const Handles&)=delete;
    ~Handles();
};

class SharedBuffer final {
    Device& device;
    uint64_t allocationId{};
    VkDeviceMemory allocation{};
    VkBuffer buffer{};
    VkSemaphore available{},consumed{};
    wire::SharedBufferInfo info{};
    std::optional<ExternalSlot> slot;
    explicit SharedBuffer(Device& d):device(d){}
    void create(uint32_t,const wire::SharedBufferInfo*,const Handles*);
public:
    SharedBuffer(const SharedBuffer&)=delete;
    ~SharedBuffer();
    static bool supported(Device&);
    static std::shared_ptr<SharedBuffer> allocate(Device&,uint32_t bytes);
    static std::shared_ptr<SharedBuffer> receive(Device&,const wire::SharedBufferInfo&,Handles);
    Handles exportHandles()const;
    const auto& description()const noexcept{return info;}
    BufferView view()const noexcept;
    TimelinePoint ready(uint64_t value)const noexcept{return {available,value};}
    TimelinePoint returned(uint64_t value)const noexcept{return {consumed,value};}
    uint64_t issued()const noexcept{return slot?slot->issued():0;}
    Producer publish(resources::Version,uint64_t value)const;
    // Pair these operations with ready/returned semaphore points on the
    // producer's submission. A new allocation has no prior reader.
    void acquire(VkCommandBuffer,Access write)const;
    void release(VkCommandBuffer,Access write)const;
};
} // namespace studio::gpu::interop
