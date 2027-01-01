#include "Common.slangh"
#include "Lanterns.slangh"
[[vk::binding(13)]] RWStructuredBuffer<uint> lightLists;
groupshared uint masks[33];
[shader("compute")]
[numthreads(128,1,1)]
void binLights(uint3 group:SV_GroupID,uint lane:SV_GroupIndex){
    uint end=(lens.lights+31)/32;
    uint address=tileBase(group.xy);
    if(lane<=end)masks[lane]=0;
    GroupMemoryBarrierWithGroupSync();
    if(frame[8].w<16400.&&!disabled(1024)){
        float2 centre=((float2(group.xy)*16.+8.)*frame[0].zw*2.-1.)*frame[1].xy;
        float2 radius=17.6*frame[0].zw*frame[1].xy;
        for(uint j=lane;j<lens.lights;j+=128){
            float4 point=lamps[j].point;
            float3 v=cameraSpace(point.xyz-deckEye(lens.eye),9);
            float2 ext=radius*abs(v.z)+point.w*sqrt(1.+centre*centre);
            if(v.z+point.w>0.&&all(abs(v.xy-v.z*centre)<=ext)){
                uint word=j/32;
                InterlockedOr(masks[word+1],1u<<(j%32));
                InterlockedOr(masks[0],1u<<word);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if(lane<=end)lightLists[address+lane]=masks[lane];
}
