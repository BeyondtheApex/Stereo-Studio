#pragma once
#include "native/Module.h"
#include <cstddef>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace studio::entities {class Registry;class Column;}
namespace studio::resources {class SharedSlots;}
namespace studio::native {

// Host-local, borrowed ports are resolved by the same schema checks as
// inter-system ports. A bounded delivery copies the live rows before return.
struct Service {
    const StudioChannel* type;
    uint32_t phase,access;
};
struct Route {
    uint32_t channel,access;
};
struct Stream {
    const StudioChannel* type;
    uint32_t service=UINT32_MAX,readers{},writers{};
    bool watched{},changes{};
    std::shared_ptr<resources::SharedSlots> leases;
    bool required()const noexcept{
        return type->kind!=STUDIO_EVENT||readers||(type->flags&STUDIO_EXPOSE);
    }
};
struct System {
    const StudioSystem* entry;
    std::vector<Route> ports;
    bool watched{};
};
class Catalog final {
public:
    std::vector<Stream> streams;
    std::vector<System> systems;
    std::vector<uint32_t> before,after,background,exposed;
    uint64_t reservedBytes{};
    size_t keyCapacity{};
    // Lifetime of all input tables must cover the compiled catalog.
    Catalog(std::span<const StudioSystem* const>,std::span<const Service> services={});
    uint32_t find(std::string_view key)const noexcept;
    static bool identifier(std::string_view)noexcept;
    static bool identifier(const char* name)noexcept{return name&&identifier(std::string_view(name));}
};
struct BusStats {
    uint64_t dispatches{},writes{},events{},commands{},mutations{},resources{},removed{},
             rejected{},overflow{},unobserved{},copiedBytes{},peakRows{},reservedBytes{};
};

// Storage belongs to a world, never a DLL. Immutable views are borrowed
// through one callback or copied to a preallocated background packet.
class Exchange final {
    struct State;
    std::unique_ptr<State> data;
public:
    struct Listening;
    struct Release {void operator()(Listening*)const noexcept;};
    using EventSet=std::unique_ptr<Listening,Release>;

    Exchange(const Catalog&,entities::Registry&);
    Exchange(const Exchange&)=delete;
    ~Exchange();
    // Bind only resolved integer routes. No lookup or callback per record.
    bool changed(uint32_t system,std::span<const StudioPort> services={})const;
    StudioPort* prepare(uint32_t system,std::span<const StudioPort> services={});
    bool commit(uint32_t system,std::span<StudioPort> services={});
    // Issue a complete owner-side batch, e.g. a decoded IPC command.
    // Structure, world, capacity and operations are checked before writing.
    bool post(uint32_t id,const StudioRows&,uint32_t flags=0);
    StudioRows read(uint32_t id)const;
    StudioSharedSlice device(uint32_t id)const;
    StudioRows changes(uint32_t id)const;
    // Last published telemetry remains visible across end() but is never
    // delivered to a system a second time. Not an independent snapshot.
    StudioRows latest(uint32_t id)const;
    uint64_t consumed(uint32_t id)const;
    void cancel(uint32_t system);
    void end();
    const BusStats& stats()const;
private:
    friend class Runtime;
    static EventSet listen(const Catalog&,std::weak_ptr<const void>,std::span<const std::string_view>);
    bool subscribe(EventSet&&,const void* owner)noexcept;
    void inherit(Exchange&)noexcept;
    void end(uint64_t frame);
    std::span<const uint32_t> pulses(uint64_t frame)const noexcept;
};
} // namespace studio::native
