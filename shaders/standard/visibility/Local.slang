// Small heterogeneous batches fit in one workgroup. Keep the visibility
// mask, compact list, command and diagnostic protocol of the scalable path.
#include "Classify.slangh"

[[vk::binding(0,0)]] StructuredBuffer<Bound> bounds;
[[vk::binding(1,0)]] StructuredBuffer<Instance> instances;
[[vk::binding(2,0)]] StructuredBuffer<Camera> views;
[[vk::binding(3,0)]] RWStructuredBuffer<uint> masks;
[[vk::binding(4,0)]] RWStructuredBuffer<uint2> visible;
[[vk::binding(5,0)]] RWStructuredBuffer<uint> command;
[[vk::binding(6,0)]] RWStructuredBuffer<uint> status;

struct LocalDraw {
    uint count,viewCount,firstInstance,capacity;
    uint vertices,first;
    int offset;
    uint indexed;
};
[[vk::push_constant]] ConstantBuffer<LocalDraw> draw;

#include "Emit.slangh"

groupshared uint bits[16];
groupshared uint prefix[16];
groupshared uint errors;
groupshared uint total;

[shader("compute")]
[numthreads(128,1,1)]
void localVisibility(uint lane:SV_GroupIndex) {
    if(lane<16)bits[lane]=0;
    if(lane==0)errors=0;
    GroupMemoryBarrierWithGroupSync();

    // Each lane owns up to four input rows. Per-row errors invalidate this
    // batch only. All lanes still reach both synchronization points.
    uint saved[4];
    for(uint i=lane;i<max(1u,draw.count);i+=128) {
        uint mask=0,flags=0;
        if(i<draw.count) {
            uint source=draw.firstInstance+i;
            mask=classify(bounds[source],instances[source].current,views,draw.viewCount,flags);
        }
        uint old;
        if(flags!=0)InterlockedOr(errors,flags,old);
        if(mask!=0)InterlockedOr(bits[i/32],1u<<(i%32),old);
        masks[i]=mask;
        saved[i/128]=mask;
    }
    GroupMemoryBarrierWithGroupSync();

    if(lane==0) {
        uint n=0;
        for(uint j=0;j<(draw.count+31)/32;++j) {
            prefix[j]=n;
            n+=countbits(bits[j]);
        }
        uint flags=errors|(n>draw.capacity?1u:0u);
        total=flags==0?n:0;
        emitCommand(draw.vertices,draw.first,draw.offset,draw.indexed,uint2(total,flags));
    }
    GroupMemoryBarrierWithGroupSync();
    for(uint i=total+lane;i<draw.capacity;i+=128)visible[i]=0;
    if(total==0)return;
    for(uint i=lane;i<draw.count;i+=128) {
        uint mask=saved[i/128];
        if(mask==0)continue;
        uint lower=(1u<<(i%32))-1u;
        uint target=prefix[i/32]+countbits(bits[i/32]&lower);
        if(target<total)visible[target]=uint2(draw.firstInstance+i,mask);
    }
}
