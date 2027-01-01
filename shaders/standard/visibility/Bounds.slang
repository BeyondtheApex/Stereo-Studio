#include "Classify.slangh"
#include "Block.slangh"

struct Classification { uint count,viewCount,firstInstance; };
[[vk::push_constant]] ConstantBuffer<Classification> range;
[[vk::binding(0,0)]] StructuredBuffer<Bound> bounds;
[[vk::binding(1,0)]] StructuredBuffer<Instance> instances;
[[vk::binding(2,0)]] StructuredBuffer<Camera> views;
[[vk::binding(3,0)]] RWStructuredBuffer<uint> masks;
[[vk::binding(4,0)]] RWStructuredBuffer<uint4> blocks;

[shader("compute")]
[numthreads(64,1,1)]
void classifyBounds(uint3 group:SV_GroupID,uint lane:SV_GroupIndex) {
    beginBlock(lane);
    uint index=group.x*64+lane;
    uint mask=0,flags=0;
    if(index<range.count) {
        uint row=range.firstInstance+index;
        mask=classify(bounds[row],instances[row].current,views,range.viewCount,flags);
        mask=recordMask(lane,mask,flags);
    }
    if(index<max(range.count,1u))masks[index]=mask;
    GroupMemoryBarrierWithGroupSync();
    if(lane==0)blocks[group.x]=finishBlock();
}
