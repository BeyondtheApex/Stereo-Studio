// A project-supplied shader. The test changes only the included constants.
#include "coefficients.slangh"

struct StudioParams { uint count; };
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> dst;

[shader("compute")]
[numthreads(32, 1, 1)]
void buildArray(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    dst[id.x] = id.x * scale + offset;
}
