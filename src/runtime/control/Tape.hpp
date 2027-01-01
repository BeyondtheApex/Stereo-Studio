#pragma once
#include "Bus.hpp"
#include "Playback.hpp"
#include <filesystem>
#include <span>
#include <string_view>

namespace studio {
struct Options;
namespace native {class Catalog;}
}

namespace studio::control {
using Point=wire::CommandPoint;

// Both a live control request and a recorded request go through this owner.
// Queries stay on the live endpoint. Recording cannot trigger program edits.
struct Receiver {
    Input& input;
    Playback& playback;
    Bus* bus;
    uint64_t epoch;
    bool readOnly{},recorded{},sealed{};
    Reply accept(const Request&,Point)const noexcept;
};

// One bounded journal per indexed playback. The owner only appends trivial
// records into reserved storage. JSON and file work happen before or after it.
class Tape final {
    wire::CommandTake take;
    std::filesystem::path output;
    size_t cursor{},first{};
    bool open{},sampled{},begun{},full{};
    bool replay()const noexcept{return output.empty();}
    wire::CommandFrame& current();
    void verify()const;
public:
    static void validate(const native::Catalog&);
    explicit Tape(const Options&,std::span<const std::filesystem::path> modules,
                  std::string_view expectedDigest={});
    void bind(const Bus*);
    // A true return consumes this poll from the journal, without a transport.
    bool poll(const Receiver&);
    Reply issue(const Receiver&,const Request&,Point)noexcept;
    Point sample(Point);
    Point begin(Point,uint64_t generation,uint64_t inputTick,double seconds);
    void complete(Bus*,uint64_t frame,uint64_t tick);
    void finish();
    size_t requests()const noexcept{return take.requests.size();}
    size_t reserved()const noexcept{
        return take.frames.capacity()*sizeof(wire::CommandFrame)+
               take.requests.capacity()*sizeof(wire::RecordedCommand);
    }
};
} // namespace studio::control
