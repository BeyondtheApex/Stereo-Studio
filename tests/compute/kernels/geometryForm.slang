#include "geometry.slangh"

struct StudioParams {
    uint count;
    uint lastIndex;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
[[vk::binding(0, 0)]] StructuredBuffer<uint> counter;
STUDIO_VERTEX_RECORD(1)
[[vk::binding(1, 0)]] RWStructuredBuffer<StudioRecord1> verts;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> tri;

[shader("compute")]
[numthreads(32,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    uint i = id.x;
    float2 xy = i==0 ? float2(-.25,-.21) : i==1 ? float2(.25,-.21) : float2(0.,.22);
    xy.x += float(counter[0] % 11u) * .012;
    verts[i].position = float4(xy + float2(-.18,1.395), 1.04, 0.);
    verts[i].normal = float4(0.,0.,1.,0.);
    verts[i].tangent = float4(1.,0.,0.,1.);
    verts[i].uv = float4(.08,.95,.11,.6);
    tri[i] = i==2 ? args.lastIndex : i;
}
