#pragma once
#include "core/ResourceView.hpp"
#include "native/Shared.h"
#include <memory>
#include <string_view>

namespace studio::resources {
class SharedSlots;
// Cold metadata is borrowed while the producer is installed. An input plan
// retains a connector and slot receipts only for a shared allocation.
struct RecordSource {
    std::string_view name,format;
    uint32_t stride{},capacity{};
    std::shared_ptr<const StudioSharedSource> device;
    std::shared_ptr<SharedSlots> leases;
};

// CPU bytes are borrowed until synchronous preparation returns. A device
// resource passes a slot and availability point with no host bytes.
// Sequence zero denotes a declared stream with no publication yet. A clear
// is distinct: it has a new nonzero sequence and a zero row count.
struct RecordView {
    uint32_t source{};
    Version version;
    Rows rows;
    std::span<const std::byte> data;
    int64_t timestampNs{};
    StudioSharedSlice device{};
};
struct Records {
    uint64_t world{},generation{},display{};
    std::span<const RecordView> views;
};
} // namespace studio::resources
