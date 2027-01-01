#include "publication.slangh"
#include "geometry.slangh"

struct StudioParams {
    uint count;
    STUDIO_PUBLICATION_ARGS(0)
    STUDIO_PUBLICATION_ARGS(1)
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_PUBLICATION(0, items)
STUDIO_PUBLICATION(1, bias)
[[vk::binding(2, 0)]] StructuredBuffer<uint> counts;
STUDIO_VERTEX_RECORD(3)
[[vk::binding(3, 0)]] RWStructuredBuffer<StudioRecord3> verts;

[shader("compute")]
[numthreads(32,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    uint i=id.x;
    uint n=itemsCount();
    uint value=0u;
    if(n==1u){
        uint4 state=items.Load4(itemsAddress(0));
        value=state.x==0u ? 1u : state.y;
        if(state.z==0u || state.w<state.z) value=255u;
    }

    uint y=biasCount()==1u ? bias.Load4(biasAddress(0)).y : 0u;
    if(n+(y<<8)!=counts[0])value=255u;
    value+=y;
    float2 xy=i==0 ? float2(-.125,-.0625) : i==1 ? float2(.125,-.0625) : float2(0.,.0625);
    xy.x+=float(value)/64.0-.375;
    verts[i].position=float4(xy.x,xy.y+1.5,1.,0.);
    verts[i].normal=float4(0.,0.,1.,0.);
    verts[i].tangent=float4(1.,0.,0.,1.);
    verts[i].uv=float4(.125,.875,.25,.625);
}
