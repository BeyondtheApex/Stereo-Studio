#pragma once
#include <chrono>
#include <cstdint>

namespace studio {
inline uint64_t solverTimeNs()noexcept{
    using namespace std::chrono;
    return uint64_t(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}
}
