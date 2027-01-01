#pragma once
#include "jobs/Enki.hpp"

namespace studio {

inline std::unique_ptr<jobs::Executor> makeJobExecutor(int requested) {
    auto cpus=std::max(1u,std::thread::hardware_concurrency());
    auto workers=requested<0?std::min(4u,cpus-1):uint32_t(requested);
    if(workers)return std::make_unique<jobs::Enki>(workers);
    return std::make_unique<jobs::Serial>();
}

inline Jobs::Jobs(int requested):Jobs(makeJobExecutor(requested)) {}

} // namespace studio
