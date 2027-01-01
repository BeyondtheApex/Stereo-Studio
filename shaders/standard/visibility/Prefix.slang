[[vk::binding(0,0)]] RWStructuredBuffer<uint4> blocks;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> command;
[[vk::binding(2,0)]] RWStructuredBuffer<uint> status;
[[vk::push_constant]] ConstantBuffer<uint4> params;

#include "Prefix.slangh"

[shader("compute")]
[numthreads(128,1,1)]
void prefixVisibility(uint lane:SV_GroupIndex) {
    uint2 result=scanBlocks(lane,params.x,params.y);
    if(lane==127) {
        command[0]=params.z;
        command[1]=result.x;
        command[2]=params.w;
        command[3]=0;
        status[0]=result.y;
    }
}
