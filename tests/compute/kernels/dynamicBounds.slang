#include "geometry.slangh"

struct StudioParams {
    uint count;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_VERTEX_RECORD(0)
[[vk::binding(0, 0)]] StructuredBuffer<StudioRecord0> verts;
[[vk::binding(1, 0)]] StructuredBuffer<uint> countIn;
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> boundsOut;

[shader("compute")]
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    uint i=id.x;
    bool valid=countIn[0]/3u<=args.count && i<countIn[0]/3u;
    if(!valid){boundsOut[i]=float4(8,0,0,0);return;}
    float3 a=verts[i*3u].position.xyz;
    float3 b=verts[i*3u+1u].position.xyz;
    float3 c=verts[i*3u+2u].position.xyz;
    float3 center=(a+b+c*2.)*.25;
    float radius=max(length(a-center),max(length(b-center),length(c-center)));
    boundsOut[i]=float4(center,radius);
}
