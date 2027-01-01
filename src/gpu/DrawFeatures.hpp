#pragma once

namespace studio::gpu {
// Only features explicitly enabled at logical-device creation. An empty
// value requests the portable one-command profile.
struct DrawFeatures {
    bool multiDrawIndirect{};
    bool drawIndirectCount{};
    bool drawIndirectFirstInstance{};
    bool fullDrawIndexUint32{};
};
} // namespace studio::gpu
