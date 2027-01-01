// Form one bounded compute dispatch and one instance draw on the device.
// Keep the logical count separate so a kernel can guard a partial last group.
struct Range {
    uint capacity;
    uint width;
    uint vertices;
};
[[vk::push_constant]] ConstantBuffer<Range> limits;
[[vk::binding(0,0)]] StructuredBuffer<uint> elements;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> commands;
[[vk::binding(2,0)]] RWStructuredBuffer<uint> status;

[shader("compute")]
[numthreads(1,1,1)]
void issueElements(){
    uint n=elements[0];
    bool allowed=n<=limits.capacity&&limits.width!=0;
    uint valid=allowed?n:0;
    status[0]=valid;
    status[1]=allowed?0:1;
    commands[0]=valid==0?0:1+(valid-1)/max(limits.width,1u);
    commands[1]=1;
    commands[2]=1;
    commands[3]=0;
    commands[4]=limits.vertices;
    commands[5]=valid;
    commands[6]=0;
    commands[7]=0;
}
