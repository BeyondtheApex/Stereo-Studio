struct StudioParams {
    uint count;
    uint bias;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
struct StudioRecord0 {
    float2 xy;
    uint index;
};
[[vk::binding(0, 0)]] StructuredBuffer<StudioRecord0> points;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> work;

[shader("compute")]
[numthreads(64,1,1)]
void mapPoints(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    work[id.x] = uint(points[id.x].xy.x + points[id.x].xy.y)
                  + points[id.x].index + args.bias;
}
