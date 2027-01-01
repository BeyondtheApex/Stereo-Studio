#pragma once
#include <cstdint>

namespace studio::jobs {
enum class Outcome { Succeeded, Failed, Skipped };

// All times relative to run() dispatch, in ns. A range can have overlapping
// partitions, so wall time summed over partitions may exceed end - start.
struct Timing {
    int64_t ready{}, start{}, end{}, busy{};
    uint64_t workers{};  // bits for worker 0..63
    uint32_t partitions{};
    Outcome outcome{};
};

} // namespace studio::jobs
