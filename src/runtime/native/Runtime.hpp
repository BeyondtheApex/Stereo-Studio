#pragma once
#include "Exchange.hpp"
#include "../entities/Handle.hpp"
#include "../resources/Records.hpp"
#include <filesystem>
#include <iosfwd>

namespace studio::native {
struct Delivery {
    uint64_t frame{};
    double seconds{};
    bool presented{},retiring{};
};
struct Sample {
    resources::Version version;
    uint64_t tick;
    Delivery delivery;
};
enum class Admission {Accepted,Skipped,Disabled,Failed};
struct Counters {
    uint64_t received{},changed{},rejected{},failed{},disabled{};
    uint64_t due{},skipped{},queued{},overflow{},lostEvents{},delivered{},retired{},cancelled{};
    uint64_t peakSlots{},reservedBytes{},copiedBytes{},peakQueueNs{},peakWorkNs{};
    double maxDelay{};
    BusStats bus;
};

// No dependency on the player, renderer, devices, physics or authored actions.
// All declared systems are compiled together, across DLL boundaries.
class Runtime {
    struct Data;
    std::unique_ptr<Data> data;
protected:
    Counters& counters()noexcept;
    void requireOwner()const;
public:
    struct Binding;
    struct Dispose {void operator()(Binding*)const noexcept;};
    using Candidate=std::unique_ptr<Binding,Dispose>;
    explicit Runtime(std::span<const std::filesystem::path> libraries,
                     std::span<const Service> services={},uint64_t dataId=0);
    ~Runtime();
    Runtime(const Runtime&)=delete;
    Runtime& operator=(const Runtime&)=delete;

    // Staged registrations are abandoned with their candidate world.
    Candidate stage(entities::Registry&,uint64_t generation,double fixedHz,bool replay);
    void activate(Candidate&&);
    // Resolve in declaration order before activation or an in-place edit.
    // Commit between dispatches. A default set unsubscribes. A replacement
    // world keeps the subscription but never inherits the previous counts.
    using EventSet=Exchange::EventSet;
    EventSet listen(std::span<const std::string_view> names)const;
    bool subscribe(EventSet&&)noexcept;
    // Borrowed through the next dispatch, rebind or world change. Repeated
    // consumers of one frame share one immutable result in declaration order.
    std::span<const uint32_t> pulses(uint64_t frame)const noexcept;
    const Catalog& catalog()const noexcept;
    Exchange& exchange();
    uint64_t world()const;
    std::span<const resources::RecordSource> sources()const noexcept;
    resources::Records capture(std::span<const uint32_t> selection,uint64_t world,uint64_t generation,uint64_t display);
    std::span<const uint32_t> before()const noexcept;
    std::string_view name(uint32_t id)const;
    entities::Handle handle(uint32_t id)const;

    Admission invoke(uint32_t id,Sample,std::span<StudioPort> services={});
    void dispatch(Sample,std::span<StudioPort> services={});
    // Drains accepted packets before dropping the last DLL reference.
    Counters finish(std::ostream* out=nullptr);
};
} // namespace studio::native
