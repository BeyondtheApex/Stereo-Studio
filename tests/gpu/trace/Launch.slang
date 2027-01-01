#include "Payload.slangh"

[[vk::binding(0,0)]] RaytracingAccelerationStructure scene;
[[vk::binding(1,0)]] RWStructuredBuffer<uint4> hits;

[shader("raygeneration")]
void launch() {
    uint i = DispatchRaysIndex().x;
    RayDesc ray;
    ray.Origin = float3(float(i & 1u) * 4.0, 0, 0);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0;
    ray.TMax = 32;
    SurfaceHit payload;
    payload.result = 0;
    TraceRay(scene, RAY_FLAG_NONE, i < 2 ? 1u : 2u, 0, 0, 0, ray, payload);
    hits[i] = payload.result;
}
