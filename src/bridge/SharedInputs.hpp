#pragma once
#include "gpu/graph/Resources.hpp"
#include "bridge/PrepareInputs.hpp"
#include "runtime/resources/Records.hpp"
#include <string>
#include <vector>

namespace studio::gpu::interop {class SharedBuffer;}
namespace studio::bridge {
// A producer negotiates native memory once, outside the frame loop. Reloads
// of a compute plan reuse this bank and its monotonically increasing returns.
class SharedInputs final {
    std::string name;
    struct Transfer;
    std::shared_ptr<Transfer> transfer;
    std::shared_ptr<resources::SharedSlots> leases;
    std::vector<std::shared_ptr<gpu::interop::SharedBuffer>> slots;
public:
    enum class State { Empty,Pending,Submitted,Ready,Superseded };
    explicit SharedInputs(const resources::RecordSource&);
    // The returned probe owns only transfer metadata, local OS handles
    // and a provider pin. No Vulkan device or renderer escapes to the reader.
    static PrepareInputs prepare(std::span<const std::shared_ptr<SharedInputs>>);
    void connect(Device&,bool startup);
    bool contains(uint32_t slot)const noexcept{return slot<slots.size();}
    // Attempt one nonblocking admission. Once submitted, a slot cannot
    // appear in another graph unless the owner publishes a new point.
    State acquire(gpu::Resources&,StudioSharedSlice,resources::Version,gpu::Id& result)const;
    void committed(StudioSharedSlice)const noexcept;
};
} // namespace studio::bridge
