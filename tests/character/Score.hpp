#pragma once
#include "character/Animation.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "contracts/Decode.hpp"

namespace studio::score_test {
// The standalone rig tests do not link the runtime. Decode their minimal
// score documents through the same generated skeleton as a full program.
inline std::optional<wire::SkeletonInput> rigInput(const nlohmann::json& document){
    const auto it=document.find("skeleton");
    if(it==document.end())return {};
    std::optional<wire::SkeletonInput> input;
    wire::detail::decodeAt("skeleton",[&]{it->get_to(input.emplace());});
    return input;
}
inline auto scoreAsset(const nlohmann::json& document){
    auto spec=rigInput(document);
    return Animation::asset(spec?&*spec:nullptr);
}
inline void compileScore(Animation& animation,const nlohmann::json& document,const Character& character,
                         const Animation::Resolve& resolve=[](const auto& path){return path;}){
    const auto spec=rigInput(document);
    const double duration=spec?document.at("duration").get<double>():0.;
    animation.compile(spec?&*spec:nullptr,duration,character,resolve);
}
}
