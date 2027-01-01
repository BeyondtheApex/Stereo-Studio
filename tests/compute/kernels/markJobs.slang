[[vk::binding(0, 0)]] RWStructuredBuffer<uint> jobs;

[shader("compute")]
[numthreads(64,1,1)]
void markJobs(uint3 id : SV_DispatchThreadID) {
    jobs[id.x] = id.x * 19u + 71u;
}
