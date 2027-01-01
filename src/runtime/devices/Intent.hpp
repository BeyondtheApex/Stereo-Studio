#pragma once
#include "contracts/generated/Outputs.hpp"
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace studio {
using Owner=wire::Owner;
inline constexpr auto& ownerNames=wire::OwnerNames;
struct HandIntent {
    bool hand=false,orientation=false,grip=false,cancelled=false;
    float weight=1;
    glm::vec3 position{};
    glm::quat rotation{1,0,0,0};
    double timestamp=0;
    Owner source=Owner::Timeline;
    wire::RuntimeStamp origin{}; // Empty for authored values.
};
struct Controls : HandIntent {
    float yaw{},pitch{},zoom=1,exposure{};
    int style=0;
};
struct Inputs {
    Controls desktop;
    HandIntent controller,left;
    bool controllerRelease{},desktopRelease{};
    wire::RuntimeStamp camera{};
    // A finite lease protects an autonomous step even if the presentation
    // owner goes idle. The expiry lives in transport time, not wall time.
    uint64_t lease{};
    double validUntil{};
    bool eligible(double at)const noexcept{return !lease||at<validUntil;}
};

namespace devices {
// Each stream has one initial value. Later observations are ordered by the
// first step at which the writer took them, including same-step releases.
struct Poll {
    uint64_t tick{};
    Inputs value;
    bool cut{};
};
struct Take {
    double rate{};
    uint64_t ticks{};
    std::vector<Poll> polls;
    const Inputs* at(uint64_t tick)const noexcept{
        if(tick>ticks||polls.empty())return nullptr;
        const auto next=std::ranges::upper_bound(polls,tick,{},&Poll::tick);
        return next==polls.begin()?nullptr:&next[-1].value;
    }
    static Take read(const wire::InputTake&);
};
} // namespace devices

// Live observations belong to one displayed transport time. Authored playback
// supplies no history because its channels already sample their own clocks.
struct InputWindow {
    const Inputs& now;
    const Inputs* previous{};
    InputWindow(const Inputs& current,const Inputs* prior=nullptr):now(current),previous(prior){}
    const Inputs& at(double when) const noexcept {
        return previous&&when+1.e-9<now.desktop.timestamp?*previous:now;
    }
};
namespace devices {
// Only the authored fallback crosses into policy selection. No scene,
// solver, transport or renderer object is required to choose an owner.
struct Target {glm::vec3 position{};bool grip{};};

struct IntentPlan {
    struct Lease{double at{},until{};Owner source=Owner::Auto;};
    struct Channel{
        // Authored retiming has its own transport. Only at orders the replay.
        // timestamp records provenance and does not select a live observation.
        struct Sample : HandIntent {double at{};};
        std::vector<Lease> leases;
        std::vector<Sample> replay;
        bool linear=false;
    };
    Channel right,left;
    std::optional<Take> take;
    std::vector<double> transitions;

    Owner owner(double when,const Inputs&,bool leftHand=false)const;
    HandIntent resolve(double when,const Inputs&,Target,bool leftHand=false)const;
    void display(double when,uint64_t tick,const Inputs&,Target,HandIntent& right,HandIntent& left)const;
};
} // namespace devices
} // namespace studio
