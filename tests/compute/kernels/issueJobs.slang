[[vk::binding(0, 0)]] RWStructuredBuffer<uint> lengths;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> commands;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint n=(lengths[0]+1u)%5u;
    lengths[0]=n;
    commands[1]=n;
    commands[2]=1u;
    commands[3]=1u;
}
