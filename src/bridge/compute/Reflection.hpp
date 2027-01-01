#pragma once
#include "contracts/generated/Outputs.hpp"
#include <cstdint>
#include <span>

namespace studio::gpu::compute {
// Packed published streams use read/read/write ByteAddressBuffer triples.
void reflect(std::span<const uint32_t> words,const wire::TemporalKernel& kernel);
struct PortLayout {
    const wire::BufferSpec* buffer{};
    const wire::TextureSpec* image{};
};
// Admission only. Match the actual compiled shader to the public contract.
void reflect(std::span<const uint32_t> words,const wire::ComputeKernel& kernel,
             std::span<const PortLayout> layouts);
}
