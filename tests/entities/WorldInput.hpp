#pragma once
#include "runtime/World.hpp"
#include <nlohmann/json.hpp>
#include "contracts/generated/OutputsJson.hpp"

namespace studio::score_test {
// The registry tests isolate world compilation from the player's other
// subsystems. No application graph, shader loader or solver is required.
inline auto readWorld(const nlohmann::json& root){
    std::optional<wire::WorldInput> input;
    if(const auto it=root.find("world");it!=root.end())it->get_to(input.emplace());
    const double duration=root.at("duration").get<double>();
    double end=duration;
    if(const auto it=root.find("sequence");it!=root.end()){
        const auto sequence=it->get<wire::SequenceInput>();
        if(sequence.time)end=sequence.time->back().at;
    }
    return World::compile(std::move(input),duration,end);
}
}
