#pragma once

#include "vendor/fpng/fpng.h"
#include <mutex>

namespace studio::photo {

// Both the linear-photo preview and the display sequence encoder can start
// concurrently. Publish fpng's CPU feature table exactly once before either.
inline void initializePng() {
    static std::once_flag init;
    std::call_once(init,fpng::fpng_init);
}

} // namespace studio::photo
