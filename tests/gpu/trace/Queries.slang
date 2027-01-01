[[vk::binding(0,0)]] RaytracingAccelerationStructure scene;

uint inspectSurface(float4 p, bool distance) {
    uint i = uint(p.x);
    RayDesc ray;
    ray.Origin = float3(float(i & 1u) * 4.0, 0, 0);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0;
    ray.TMax = 32;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, i < 2 ? 1u : 2u, ray);
    while (query.Proceed()) {}
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return 0xffffffffu;
    return distance ? asuint(query.CommittedRayT()) : query.CommittedInstanceID();
}

[shader("fragment")]
uint inspectPixel(float4 p : SV_Position) : SV_Target0 {
    return inspectSurface(p,false);
}

[shader("fragment")]
uint inspectDistance(float4 p : SV_Position) : SV_Target0 {
    return inspectSurface(p,true);
}

[[vk::binding(1,0)]] RWStructuredBuffer<uint> commands;

[shader("compute")]
[numthreads(1,1,1)]
void issueRays() {
    // Exercise both a misaligned descriptor prefix and over-limit rejection.
    commands[0] = 1234;
    commands[1] = 4;
    commands[2] = commands[3] = 1;
    commands[4] = 5;
    commands[5] = commands[6] = 1;
}

[[vk::binding(2,0)]] StructuredBuffer<float> depth;
[[vk::binding(3,0)]] RWStructuredBuffer<float4> positions;

[shader("compute")]
[numthreads(3,1,1)]
void deform(uint3 id : SV_DispatchThreadID) {
    const float2 vertices[3] = {float2(-1,-1), float2(1,-1), float2(0,1)};
    positions[id.x] = float4(vertices[id.x],depth[0],1);
}
