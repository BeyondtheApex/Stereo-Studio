#include "publication.slangh"
struct StudioParams {
    uint keysN;
    STUDIO_PUBLICATION_ARGS(0)
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_PUBLICATION(0, packets)
[[vk::binding(1, 0)]] StructuredBuffer<uint> keys;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> rows;

[shader("compute")]
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    for(uint j=id.x;j<packetsCount();j+=GRID_WIDTH){
        uint key=packets.Load(packetsAddress(j)+ID_OFFSET);
        uint lo=0u,hi=args.keysN;
        while(lo<hi){
            uint mid=lo+(hi-lo)/2;
            if(keys[mid]<key)lo=mid+1;
            else hi=mid;
        }
        if(lo>=args.keysN)continue;
        if(keys[lo]!=key)continue;
        uint old;
        InterlockedCompareExchange(rows[lo],0u,j+1u,old);
        if(old!=0u)InterlockedExchange(rows[lo],0xffffffffu);
    }
}
