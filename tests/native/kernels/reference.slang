#include "publication.slangh"
#include "geometry.slangh"

struct StudioParams {
    uint count;
    STUDIO_PUBLICATION_ARGS(0)
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_PUBLICATION(0, base)
STUDIO_MATRIX_RECORD(1)
[[vk::binding(1, 0)]] RWStructuredBuffer<StudioRecord1> dst;

[shader("compute")]
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    uint i=id.x,a=baseAddress(i);
    dst[i].c0=asfloat(base.Load4(a)); dst[i].c1=asfloat(base.Load4(a+16));
    dst[i].c2=asfloat(base.Load4(a+32));
    float4 value=asfloat(base.Load4(a+48));
    if(i==LEAD_HEAD)value.xyz+=float3(.125,.25,-.125);
    if(i==GUEST_HEAD)value.xyz+=float3(-.25,.125,.125);
    dst[i].c3=value;
}
