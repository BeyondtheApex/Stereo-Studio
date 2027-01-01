#include "core.slang"
[[vk::binding(13,0)]] StructuredBuffer<float4> liquid;
[[vk::binding(14,0)]] RWStructuredBuffer<float> heights;
// Upper envelope of the actual PBD fluid. Neighbours are later filtered for shading.
[shader("compute")]
[numthreads(8,8,1)]
void liquidSurface(uint3 id:SV_DispatchThreadID){
    if(any(id.xy>=41))return;
    float2 xy=(float2(id.xy)-20)*(.075/20);
    float2 q=xy+world.apparatus.xy;
    float h=world.apparatus.z+.022;
    float radius=world.simulation.x*2.75;
    if(dot(xy,xy)<.077*.077){
        for(uint i=0;i<uint(world.simulation.w);i++){
            float3 p=liquid[i].xyz;
            float2 r=p.xz-q;
            float z=dot(r,r)/(radius*radius);
            if(z<1)h=max(h,p.y+world.simulation.x*(1.-z*1.76));
        }
    }
    heights[id.x+id.y*41]=h;
}
