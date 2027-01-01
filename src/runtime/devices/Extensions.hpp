#pragma once
#include "runtime/native/Runtime.hpp"
#include "native/Interaction.h"
#include <vector>

namespace studio {
struct Inputs;
struct FixedPublication;
namespace devices {
// Optional player bindings. Only systems declaring these ports can edit
// a device sample. A generic module never sees these payloads.
class Extensions final:public native::Runtime {
    std::vector<StudioControlResult> receipts;
    std::vector<uint8_t> controls;
    std::vector<StudioEvent> actions;
public:
    explicit Extensions(std::span<const std::filesystem::path> paths);
    void activate(Candidate&&);
    uint32_t transform(uint32_t id,Inputs&,const FixedPublication&,uint64_t frame,double time=0,bool live=true);
    void publish(const FixedPublication&,native::Delivery);
};
} // namespace devices
} // namespace studio
