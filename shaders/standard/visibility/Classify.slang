[[vk::binding(0,0)]] StructuredBuffer<float4> spheres;
[[vk::binding(1,0)]] StructuredBuffer<float4> planes;
[[vk::binding(2,0)]] RWStructuredBuffer<uint> masks;
[[vk::binding(3,0)]] RWStructuredBuffer<uint4> blocks;
[[vk::push_constant]] ConstantBuffer<uint4> params;

#include "Block.slangh"

[shader("compute")]
[numthreads(64,1,1)]
void classifyVisibility(uint3 group:SV_GroupID,uint lane:SV_GroupIndex) {
    beginBlock(lane);
    uint index=group.x*64+lane;
    uint mask=0;
    uint flags=0;
    if(index<params.x) {
        float4 bound=spheres[index];
        float overrideRadius=asfloat(params.z);
        float radius=overrideRadius>=0.0 ? overrideRadius : bound.w;
        if(!all(isfinite(bound.xyz)) || !isfinite(radius) || radius<0.0)flags|=2u;
        for(uint eye=0;eye<params.y;++eye) {
            bool inside=true;
            for(uint j=0;j<6;++j) {
                float4 p=planes[6*eye+j];
                float magnitude=length(p.xyz);
                if(!all(isfinite(p)) || !isfinite(magnitude) || magnitude==0.0)flags|=4u;
                if(dot(p,float4(bound.xyz,1.0)) < -radius*magnitude)inside=false;
            }
            if(inside)mask|=1u<<eye;
        }
        mask=recordMask(lane,mask,flags);
    }
    if(index<max(params.x,1u))masks[index]=mask;
    GroupMemoryBarrierWithGroupSync();
    if(lane==0)blocks[group.x]=finishBlock();
}
