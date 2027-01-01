[[vk::binding(0,0)]] RWStructuredBuffer<uint4> blocks;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> command;
[[vk::binding(2,0)]] RWStructuredBuffer<uint> status;
struct Draw {
    uint groups,capacity,count,first;
    int offset;
    uint indexed;
};
[[vk::push_constant]] ConstantBuffer<Draw> draw;

#include "Prefix.slangh"
#include "Emit.slangh"

[shader("compute")]
[numthreads(128,1,1)]
void visibleCommand(uint lane:SV_GroupIndex) {
    uint2 result=scanBlocks(lane,draw.groups,draw.capacity);
    if(lane==127)emitCommand(draw.count,draw.first,draw.offset,draw.indexed,result);
}
