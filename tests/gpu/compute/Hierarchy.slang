[[vk::binding(0,0)]] RaytracingAccelerationStructure scene;
[[vk::binding(1,0)]] RWStructuredBuffer<uint4> hits;

[shader("compute")]
[numthreads(4,1,1)]
void inspectHierarchy(uint3 id:SV_DispatchThreadID) {
    RayDesc ray;
    ray.Origin = float3(float(id.x & 1u) * 4.0, 0, 0);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0;
    ray.TMax = 32;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, id.x < 2 ? 1u : 2u, ray);
    while (query.Proceed()) {}
    uint4 value = 0xffffffffu;
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        value = uint4(query.CommittedInstanceID(), query.CommittedPrimitiveIndex(),
                      asuint(query.CommittedRayT()), query.CommittedInstanceIndex());
    }
    hits[id.x] = value;
}
