#pragma once
#include <stdint.h>

// The two words form one local identity. A zero world denotes a broadcast
// where permitted. A key alone can be reused in another world.
typedef struct StudioEntity {
#ifdef __cplusplus
    uint64_t world{}, key{};
    explicit constexpr operator bool() const noexcept {return world!=0;}
    constexpr bool operator==(const StudioEntity&) const noexcept=default;
#else
    uint64_t world, key;
#endif
} StudioEntity;
