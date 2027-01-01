#pragma once
#include "Plan.hpp"
#include <array>

namespace studio::render {
struct Revision {
    uint64_t epoch{},sequence{};
    bool operator==(const Revision&)const=default;
};
struct TransferCost {
    uint64_t publications{},hits{},busy{},ranges{},uploadedBytes{},comparedBytes{};
    uint32_t pages{};
};
struct TableView {
    Input records;
    uint32_t count{};
    std::optional<Input> length;
    // Assemble an atomic host-table pair, rejecting a length from any
    // other publication. Device-generated counts can be bound separately.
    std::array<Input,2> counted()const;
};
enum class Tail { Exact, Zero };

// Mapped input for a single, reflected structured-buffer port. Rows keep
// their declared capacity. A variable-length consumer can request a separate
// uint length port, or explicitly define missing rows as zero-valued records.
// A busy ring is never overwritten. No queue or thread is owned by this class.
class Table final {
    struct State;
    std::unique_ptr<State> state_;
public:
    // Validate type, stride and optional count before choosing a device.
    // Returns the exact declared capacity in records.
    static uint32_t recordCapacity(const Plan&,std::string_view port,uint32_t stride,std::string_view lengthPort={});
    Table(Device&,const Plan&,std::string_view port,uint32_t stride,uint32_t pages=3,
          Tail=Tail::Exact,std::string_view lengthPort={});
    ~Table();
    Table(const Table&)=delete;
    Table& operator=(const Table&)=delete;
    uint32_t stride()const;
    uint32_t capacity()const;
    // Optional cold allocation of a bounded prefix. Does not upload, pin,
    // publish a revision or change the current writer.
    void reserve(uint32_t pages);
    std::optional<TableView> latest(Revision)const;
    std::optional<TableView> write(Revision,std::span<const std::byte> rows);
    TransferCost costs()const;
};
} // namespace studio::render
