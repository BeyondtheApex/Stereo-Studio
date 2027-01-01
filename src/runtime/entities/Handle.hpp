#pragma once
#include "native/Entity.h"
#include <cstdint>
#include <type_traits>

namespace studio::entities {

// Process-local handle. Both words participate in identity. Persist scoped
// names in IR and recordings, never a scheduler slot or this token.
using Handle=StudioEntity;
static_assert(sizeof(Handle)==16&&std::is_standard_layout_v<Handle>&&std::is_trivially_copyable_v<Handle>);

} // namespace studio::entities
