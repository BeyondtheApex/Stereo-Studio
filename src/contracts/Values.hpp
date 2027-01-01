#pragma once
#include "generated/Properties.hpp"
#include <glm/glm.hpp>
#include <array>
#include <cmath>
#include <optional>
#include <span>

namespace studio::contract {

// Cold property admission for IR, native control and process adapters.
// A boolean is a different wire type and cannot be substituted with 0 or 1.
inline std::optional<glm::vec4> numberValue(const Property& p, std::span<const double> values) noexcept {
    if(p.kind==Kind::Boolean)return std::nullopt;
    const std::size_t n=p.kind==Kind::Quaternion?4:p.kind==Kind::Vector?3:1;
    if(values.size()!=n)return std::nullopt;
    glm::vec4 v(0.f);
    double length2=0;
    for(std::size_t i=0;i<n;++i){
        const double a=values[i];
        if(!std::isfinite(a)||a<p.low||a>p.high)return std::nullopt;
        length2+=a*a;
        v[static_cast<int>(i)]=static_cast<float>(a);
    }
    if(p.minLength>0){
        if(length2<=p.minLength*p.minLength)return std::nullopt;
        v=glm::normalize(v);
    }
    return v;
}

inline std::optional<glm::vec4> booleanValue(const Property& p, bool value) noexcept {
    if(p.kind!=Kind::Boolean)return std::nullopt;
    return glm::vec4(value?1.f:0.f,0.f,0.f,0.f);
}
}
