#pragma once
#include <functional>

namespace studio::wire {struct ComputePlan;}
namespace studio::bridge {
// Cold preparation on the reload reader. False means retry this revision.
// Only the graphics adapter knows the consumer's compute plan.
using PrepareInputs=std::function<bool(const wire::ComputePlan&)>;
} // namespace studio::bridge
