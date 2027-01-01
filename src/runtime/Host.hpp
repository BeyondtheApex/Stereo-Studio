#pragma once
#include "contracts/generated/RuntimeIR.hpp"
#include "native/Runtime.hpp"
#include <thread>

namespace studio::runtime {

// Trusted bindings are supplied by the embedding application, never by an IR.
// Only bindings selected by this RuntimeIR are instantiated.
struct Module {
    std::string_view name;
    std::filesystem::path library;
};
class Input {
    friend class Host;
    uint64_t world{};
    uint32_t channel{UINT32_MAX};
    Input(uint64_t world,uint32_t channel):world(world),channel(channel){}
public:
    Input()=default;
};
// An opaque, epoch-checked handle. Data returned by Host::records is
// borrowed only until the next mutation, installation or close.
class Column {
    friend class Host;
    uint64_t world{};
    uint32_t index{UINT32_MAX};
    Column(uint64_t id,uint32_t value):world(id),index(value){}
public:
    Column()=default;
};
struct Step {
    resources::Version version;
    double seconds{};
    // Event counts in declaration order. Valid until the next step, successful
    // install or close. A repeated read cannot consume an event a second time.
    std::span<const uint32_t> events;
};

// A fixed-step, display-independent host for the existing registry and native
// scheduler. Calls are serialized on its owner thread. No worker or clock is
// created unless a module asks for one. Installation and close are cold paths.
class Host final {
    struct State;
    struct Access;
    friend class Mailbox;
    native::Runtime& systems()const;
    const std::thread::id owner;
    std::unique_ptr<State> active;
    uint64_t generation{};
    bool busy{};
    void checkOwner()const;
    State& current()const;
public:
    Host();
    ~Host();
    Host(const Host&)=delete;
    Host& operator=(const Host&)=delete;

    // Validate and bind the entire candidate before replacing the current
    // world. Failure preserves the old clock, pending commands and readers.
    void load(const std::filesystem::path&,std::span<const Module> allowed={},bool replay=false);
    void install(const wire::RuntimeIR&,std::span<const Module> allowed={},bool replay=false);
    entities::Handle entity(std::string_view space,std::string_view name)const;
    entities::Handle create(std::string_view space,std::string_view name);
    bool alive(entities::Handle)const;
    bool destroy(entities::Handle);
    Column column(std::string_view name,std::string_view layout,uint32_t stride,uint32_t capacity)const;
    resources::RecordView records(Column)const;
    std::span<const entities::Handle> owners(Column)const;
    void put(Column,entities::Handle,std::span<const std::byte>);
    bool remove(Column,entities::Handle);
    Input input(std::string_view name,std::string_view format,uint32_t stride)const;

    // Rows queued for the next owner step, excluding previous dispatches.
    uint32_t pending(Input)const;
    // Copy a single typed, bounded input batch for the next owner step. All
    // records are validated before the first row is committed.
    bool post(Input,std::span<const std::byte>,std::span<const StudioMark>,int64_t timestampNs);
    Step step();
    resources::Version version()const;
    uint32_t fixedHz()const;
    double seconds()const;
    std::span<const std::string> events()const;

    // Source metadata lasts until replacement or close. Rows are borrowed
    // until the next capture, step, successful install or close.
    std::span<const resources::RecordSource> sources()const;
    resources::Records capture(resources::Version,std::span<const uint32_t> selection);
    native::Counters close();
};

} // namespace studio::runtime
