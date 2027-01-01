#pragma once
namespace studio {
struct Device;
struct Options;
namespace wire { struct ComputePlan; }
int runCompute(Device&,const Options&,wire::ComputePlan);
}
