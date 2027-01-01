struct StudioParams {
    uint draws;
    uint bad;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> cmd;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> items;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    items[0]=0xfefeu;
    items[1]=args.draws;
    items[2]=0xfdfdu;
    cmd[0]=0xdadau;
    for(uint i=0;i<3;i++){
        uint k=i*8+1;
        cmd[k]=3u;
        cmd[k+1]=1u;
        cmd[k+2]=args.bad==i ? 9u : 3u*i;
        cmd[k+3]=0u;
        cmd[k+4]=0u;
        cmd[k+5]=cmd[k+6]=cmd[k+7]=0xeeeeu;
    }
}
