#pragma once
#include "renderer/Plan.hpp"

namespace fixture {
using namespace studio;
using namespace studio::render;

// Only for the fixed, infallible inputs of Cost.ts. This host links
// the adapter and the recording kernel directly. It has no PassSet.
class Direct {
    struct State;
    std::unique_ptr<State> s;
public:
    Direct(Device&,const Plan&,bool queue,uint32_t count);
    ~Direct();
    Receipt run(uint32_t slot,bool copies,const Sample&);
    bool ready(Receipt);
    std::span<const std::byte> read(Receipt,uint32_t index);
    void enableTiming();
    double gpu(Receipt);
    double queueGpu(Receipt);
    Costs costs()const;
};
}
