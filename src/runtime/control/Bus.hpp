#pragma once
#include "Protocol.hpp"
#include <array>
#include <span>
#include <vector>

namespace studio::native {class Runtime;}
namespace studio::control {

// A mailbox request is first queued, then rechecked at the next owner
// boundary. Only a successful consuming system commits a delivery receipt.
// Ports are numbers scoped to the active epoch. No module pointer escapes.
class Bus final {
    struct Item {
        uint64_t connection{},epoch{};
        Time sample{},until{};
        wire::RuntimeParcel parcel{};
        wire::RuntimeReceipt receipt{};
        Result result{Result::Stale};
    };
    std::array<Item,64> tickets{};
    std::array<uint32_t,capacity> queued{};
    uint32_t pending{};
    uint64_t serial{},delivered{},refused{};
    native::Runtime* owner;
    std::vector<wire::RuntimePort> descriptions;
    void reject(Item&,Result)noexcept;
    Result inspect(const Command&,Reply&,bool locked)const;
    Result accept(const Request&,Reply&,bool locked);
public:
    explicit Bus(native::Runtime& host);
    std::span<const wire::RuntimePort> ports()const noexcept{return descriptions;}
    Result request(const Request&,Reply&,bool locked)noexcept;
    Result receipt(uint64_t connection,uint64_t epoch,Time ticket,
                   std::optional<wire::RuntimeReceipt>&)const noexcept;
    void telemetry(wire::RuntimeStatus&)const;
    void expire(uint64_t connection,uint64_t epoch,Time clock);
    void begin(uint64_t connection,uint64_t epoch,Time clock);
    void complete(uint64_t frame,uint64_t tick);
};
} // namespace studio::control
