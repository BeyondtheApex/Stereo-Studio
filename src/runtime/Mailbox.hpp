#pragma once
#include "Host.hpp"
#include "control/Bus.hpp"
#include "control/Port.hpp"

namespace studio::runtime {
// Optional transport adapter to the same native catalog as the scene host.
// No worker is started unless the embedding application supplies a channel.
class Mailbox final {
    Host& host;
    uint64_t world;
    control::Bus bus;
    std::unique_ptr<control::Port> port;
    void check()const;
public:
    explicit Mailbox(Host&,std::string_view channel={});
    control::Reply request(const control::Request&,uint64_t connection,control::Time nowUs);
    Step step(uint64_t connection,control::Time nowUs);
    // Drain one bounded batch on the owner, then complete the consumed
    // tickets only after the bound systems have finished this fixed step.
    Step step();
    uint64_t connection()const;
    std::span<const wire::RuntimePort> ports()const;
};
}
