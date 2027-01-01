#include "geometry.slangh"

struct StudioParams {
    uint count;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_VERTEX_RECORD(0)
[[vk::binding(0, 0)]] RWStructuredBuffer<StudioRecord0> verts;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> order;

[shader("compute")]
[numthreads(32,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    uint i=id.x, j=i%3u, item=i/3u;
    float2 d=j==0 ? float2(-.075,-.06) : j==1 ? float2(.075,-.06) : float2(0,.08);
    float x=-.32+.22*float(item);
    verts[i].position=float4(d+float2(x,1.395),1.04,0);
    verts[i].normal=float4(0,0,1,0);
    verts[i].tangent=float4(1,0,0,1);
    verts[i].uv=float4(.125+.125*item,.875,.25,.625);
    order[i]=i;
}
