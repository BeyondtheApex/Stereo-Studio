struct StudioParams {
    uint limit;
    uint padded;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
[[vk::binding(0, 0)]] StructuredBuffer<uint2> compacted;
[[vk::binding(1, 0)]] StructuredBuffer<uint> info;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> cmd;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> items;

[shader("compute")]
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint i=id.x;
    if(i>=args.limit)return;
    // The validation control changes just one scalar. It submits all
    // available slots, with zero instances in unused commands.
    if(i==0)items[0]=args.padded!=0u ? args.limit : info[1];
    cmd[i*4u]=3u;cmd[i*4u+1u]=uint(i<info[1]);
    cmd[i*4u+2u]=3u*compacted[i].x;cmd[i*4u+3u]=0u;
}
