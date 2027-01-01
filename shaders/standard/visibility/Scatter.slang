[[vk::binding(0,0)]] StructuredBuffer<uint> masks;
[[vk::binding(1,0)]] StructuredBuffer<uint4> blocks;
[[vk::binding(2,0)]] StructuredBuffer<uint> command;
[[vk::binding(3,0)]] RWStructuredBuffer<uint2> visible;
struct Range { uint count,capacity,firstInstance,pad; };
[[vk::push_constant]] ConstantBuffer<Range> params;

[shader("compute")]
[numthreads(64,1,1)]
void scatterVisibility(uint3 group:SV_GroupID,uint lane:SV_GroupIndex) {
    uint i=group.x*64+lane;
    uint limit=command[1];
    // Disjoint regions. Always define the complete destination, including
    // the tail and any rejected frame. No separate fill pass is needed.
    if(i>=limit && i<params.capacity)visible[i]=uint2(0,0);
    if(i>=params.count || limit==0)return;
    uint mask=masks[i];
    if(mask==0)return;
    uint4 block=blocks[group.x];
    uint lower=(1u<<(lane%32))-1u;
    uint before=lane<32 ? countbits(block.x&lower) : countbits(block.x)+countbits(block.y&lower);
    uint target=block.w+before;
    if(target<limit)visible[target]=uint2(params.firstInstance+i,mask);
}
