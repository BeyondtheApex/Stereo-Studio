struct StudioParams {
    uint count;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> dst;

[shader("compute")]
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    dst[id.x]=id.x*3u+5u;
}
