#include "geometry.slangh"

struct StudioParams {
    uint count;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_MATRIX_RECORD(0)
[[vk::binding(0, 0)]] RWStructuredBuffer<StudioRecord0> dst;

[shader("compute")]
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    dst[id.x].c0=float4(1,0,0,0); dst[id.x].c1=float4(0,1,0,0);
    dst[id.x].c2=float4(0,0,1,0); dst[id.x].c3=float4(0,0,0,1);
}
