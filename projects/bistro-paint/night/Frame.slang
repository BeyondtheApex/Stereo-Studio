#include "../Daylight.slangh"
struct Key { float x; float y; float z; float power; uint count; };
[[vk::push_constant]] ConstantBuffer<Key> key;
[[vk::binding(0)]] StructuredBuffer<float4> camera;
[[vk::binding(1)]] RWStructuredBuffer<float4> frame;
groupshared float2 exposure[32];

[shader("compute")]
[numthreads(32,1,1)]
void setMoon(uint3 tid : SV_DispatchThreadID) {
    uint i=tid.x;
    if(i<key.count)
        frame[i]=i==4 ? float4(key.x,key.y,key.z,key.power) : camera[i];
    // A stationary world-space footprint smooths the entrance transition
    // without a dependency on frame rate, motion history or view direction.
    float3 center=.5*(camera[6].xyz+camera[key.count-8].xyz);
    float2 cell=float2(i%5,i/5)-2.;
    float w=i<25 ? exp2(-.50*dot(cell,cell)) : 0.;
    float sky=daylightAt(center+float3(cell.x,0,cell.y)*.72).x;
    exposure[i]=float2(w*sky,w);
    GroupMemoryBarrierWithGroupSync();
    if(i==0) {
        float2 total=0;
        [unroll]for(uint j=0;j<25;j++)total+=exposure[j];
        frame[key.count]=float4(smoothstep(.001,.119,total.x/total.y),0,0,0);
    }
}
