#pragma once

namespace studio::gpu {
// SPIR-V arithmetic capabilities are independent of image formats and
// of the optional ability to use 16-bit elements in storage interfaces.
struct ArithmeticFeatures {
    bool float16{},int16{};
    constexpr void include(ArithmeticFeatures other)noexcept{
        float16|=other.float16;
        int16|=other.int16;
    }
    constexpr bool permits(ArithmeticFeatures needs)const noexcept{
        return (!needs.float16||float16)&&(!needs.int16||int16);
    }
};
}
