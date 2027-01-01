// Test-only input is [requested count, independent write bound, payload...]
// in a buffer. The host never reads the command used by the second kernel.
[[vk::binding(0,0)]] StructuredBuffer<uint> request;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> result;
[[vk::push_constant]] ConstantBuffer<uint4> params;

[shader("compute")]
[numthreads(1,1,1)]
void produce() {
    uint n=request[params.z];
    uint count=n<=params.x ? n : 0u;
    result[0]=0; // Guard. The indirect command starts at byte four.
    result[1]=count/params.y+uint(count%params.y!=0);
    result[2]=1;
    result[3]=1;
}

[shader("compute")]
[numthreads(64,1,1)]
void consume(uint3 tid:SV_DispatchThreadID) {
    // A deliberately independent bound proves the actual number of groups
    // dispatched, including when the producer rejects an excessive count.
    uint i=tid.x;
    if(i<min(request[1],params.x))
        result[i]=((request[2+i]^params.z)*1664525u)+params.w;
}

[shader("compute")]
[numthreads(2,2,1)]
void grid(uint3 tid:SV_DispatchThreadID) {
    uint i=tid.x+tid.y*4+tid.z*16;
    result[i]=request[i+2]+i;
}

// The caller repeats the active pair for a missing stream. A zero count
// suppresses all reads and writes through the repeated descriptors.
[[vk::binding(2,0)]] StructuredBuffer<uint> other;
[[vk::binding(3,0)]] RWStructuredBuffer<uint> otherResult;

[shader("compute")]
[numthreads(64,1,1)]
void streams(uint3 tid:SV_DispatchThreadID) {
    uint i=tid.x;
    if(i<params.x)result[i]=request[i]^params.z;
    if(i<params.y)otherResult[i]=other[i]+params.w;
}
