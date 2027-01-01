#pragma once
#include "renderer/Session.hpp"
#include "runtime/Host.hpp"

namespace studio::bridge {
// Aggregate every fixed step between two presentations. An event can trigger
// several consumers. Re-reading an owner step never replays its signals.
class Events final {
    struct Binding {
        uint32_t channel{};
        uint64_t count{},sequence{};
        render::Event target;
    };
    runtime::Host& host;
    render::Session& session;
    resources::Version previous;
    uint64_t installation{};
    std::vector<Binding> bindings;
    std::vector<render::Signal> pending;
    uint64_t delivered{},merged{};
    std::vector<Binding> resolve(std::span<const std::string>)const;
    void reconnect(std::vector<Binding>);
    void validate()const;
public:
    Events(runtime::Host&,render::Session&);
    // Reject unavailable event sources before changing the renderer.
    void replace(const render::Session::Prepared&);
    bool observe(const runtime::Step&);
    std::span<const render::Decision> advance(render::Pulse);
    uint64_t signals()const{return delivered;}
    uint64_t coalesced()const{return merged;}
};
}
