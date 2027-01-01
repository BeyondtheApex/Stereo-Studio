#pragma once
#include "Compiled.hpp"

namespace studio::render::detail {
std::string inspectRecording(const Plan::Data&,std::span<const Pass>,std::span<const gpu::Id>,
                             const gpu::Graph&,std::span<const gpu::PassRange>,const gpu::DebugLabels&,
                             Receipt,uint32_t timedSteps,const Costs&);
}
