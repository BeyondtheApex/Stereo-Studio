#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <span>
#include <optional>

namespace studio {
struct GraphPlan;
struct ShaderInterface;
namespace wire {struct GraphNode;struct OutputPlan;}
enum FilterUse : uint32_t { ForDisplay=1,ForCapture=2 };
struct FilterTarget {
    uint32_t divisor=1;
    bool scalar=false;
    bool operator==(const FilterTarget&)const=default;
};
// Index zero is the scene's original linear stereo image. Higher indices
// address scratch targets. No resource names are resolved while recording.
struct FilterStep {
    std::string kernel;
    std::array<uint32_t,3> inputs{};
    uint32_t output{},use{};
    bool operator==(const FilterStep&)const=default;
};
struct FilterPlan {
    std::vector<FilterTarget> targets;
    std::vector<FilterStep> steps;
    uint32_t display{},capture{};
    bool operator==(const FilterPlan&)const=default;
};
GraphPlan compileGraph(std::span<const wire::GraphNode>,const ShaderInterface&,std::optional<wire::OutputPlan>);
}
