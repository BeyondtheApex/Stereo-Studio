#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <span>
#include <string>
namespace studio::assets {
using Digest=std::array<std::uint8_t,32>;
Digest digest(std::span<const std::byte>);
std::string hexDigest(std::span<const std::byte>);
}
