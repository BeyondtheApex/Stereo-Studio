#include "Reflection.hpp"
#include <bit>
#include <cmath>
#include <stdexcept>

// A separate translation unit with interprocedural optimization disabled
// makes each destination observable after the stopwatch stops.
std::uint64_t studio::test::observe(std::span<const Evaluation> rows,std::span<const Write> writes) {
    std::uint64_t digest=14695981039346656037ull;
    for(const auto& op:writes) {
        const auto value=contract::read(op.slot,rows[op.row]);
        if(!value)throw std::runtime_error("Missing reflected value");
        digest=(digest^std::uint32_t(op.id))*1099511628211ull;
        for(int i=0;i!=4;++i) {
            if(!std::isfinite((*value)[i]))throw std::runtime_error("Non-finite property");
            digest=(digest^std::bit_cast<std::uint32_t>((*value)[i]))*1099511628211ull;
        }
    }
    return digest;
}
