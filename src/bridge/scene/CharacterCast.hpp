#pragma once
#include "character/Character.hpp"
#include <span>

namespace studio {
// The source slot identifies actors with the same immutable mesh and materials.
struct CastMember {const Character* character{};uint32_t source{};};
using CastView=std::span<const CastMember>;
}
