// Test fixture. Both command layouts begin at a non-descriptor-aligned
// offset. The first index in the exposed view is intentionally invalid.
[[vk::binding(0,0)]] StructuredBuffer<uint> request;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> command;
[[vk::binding(2,0)]] RWStructuredBuffer<uint> indices;

[shader("compute")]
[numthreads(64,1,1)]
void generateDraw(uint3 tid:SV_DispatchThreadID) {
    uint i=tid.x;
    if(i==0) {
        command[0]=0;
        for(uint j=0;j<5;++j)command[1+j]=request[j];
    }
    if(i<=request[8]) {
        uint value=i<2 ? 0xffffffffu : request[5]+(i-2)%3;
        if(i>0 && i-1==request[6])value=request[7];
        indices[i]=value;
    }
}
