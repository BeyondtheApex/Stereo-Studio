#pragma once
#include "runtime/Program.hpp"
#include "contracts/generated/Bindings.hpp"
#include <span>

namespace studio::test {
struct Write {
    std::uint32_t row;
    contract::Slot slot;
    contract::PropertyId id;
    glm::vec4 value;
};
std::uint64_t observe(std::span<const Evaluation> rows,std::span<const Write> writes);
}
