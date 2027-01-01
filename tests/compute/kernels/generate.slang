#include "publication.slangh"
#include "solver.slangh"
#include "geometry.slangh"

struct StudioParams {
    uint capacity;
    uint radius;
    STUDIO_PUBLICATION_ARGS(0)
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_PUBLICATION(0, points)
STUDIO_VERTEX_RECORD(1)
[[vk::binding(1, 0)]] RWStructuredBuffer<StudioRecord1> verts;

[shader("compute")]
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint i=id.x;
    if(i>=args.capacity || i>=pointsCount() || !solverPositionLayout(args.studioInput0Stride))return;
    float3 p=solverPosition(points,pointsAddress(i),args.studioInput0Stride)+float3(0,0,.375);
    float r=asfloat(args.radius);
    for(uint j=0;j<3;j++){
        uint k=3u*i+j;
        float2 d=j==0 ? float2(-r,-.5*r) : j==1 ? float2(r,-.5*r) : float2(0,.5*r);
        verts[k].position=float4(p+float3(d,0),0);
        verts[k].normal=float4(0,0,1,0);
        verts[k].tangent=float4(1,0,0,1);
        verts[k].uv=float4(.125,.875,.25,.625);
    }
}
