#pragma once
#include "../graph/Resources.hpp"
#include <array>
#include <memory>
#include <vector>

namespace studio::gpu::interop {
// Optional import service. Handles are process-local NT handles borrowed
// only during import. A native lease keeps the exporting owner alive.
struct Surface {
    VkFormat format{};
    VkExtent2D extent{};
    uint32_t layers{};
    VkDeviceSize bytes{};
    uint32_t usage{};
};
enum class Transport { D3D12, OpaqueWin32 };
struct Identity {
    std::array<uint8_t,8> luid{};
    std::array<uint8_t,VK_UUID_SIZE> deviceUUID{},driverUUID{};
    uint32_t mask{};
    uint64_t device{};
};
class ExternalMemory final {
    struct Allocation {
        VkBuffer buffer{};
        VkImage image{};
        VkDeviceMemory memory{};
    };
    Device& owner;
    Identity adapter{};
    Transport transport;
    VkExternalMemoryHandleTypeFlagBits memoryHandle{};
    VkExternalSemaphoreHandleTypeFlagBits fenceHandle{};
    std::vector<Surface> shapes;
    std::vector<Allocation> allocations;
    std::array<VkSemaphore,2> fences{};
    VkDeviceSize total{};
public:
    explicit ExternalMemory(Device&,std::span<const Surface>,Transport=Transport::D3D12);
    ExternalMemory(const ExternalMemory&)=delete;
    ~ExternalMemory();
    const Identity& identity()const{return adapter;}
    void importHandles(std::span<void* const>,void* ready,void* returned,
                       std::span<const uint32_t> types={},std::span<const uint64_t> sizes={});
    Resources::Mounted resource(uint32_t slot,uint32_t index,std::shared_ptr<const void> lease)const;
    VkSemaphore ready()const{return fences[0];}
    VkSemaphore returned()const{return fences[1];}
    VkDeviceSize requiredBytes()const{return total;}
};
}
