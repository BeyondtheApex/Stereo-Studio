#include "../Payload.slangh"

[[vk::binding(0,0)]] RaytracingAccelerationStructure scene;
[[vk::binding(1,0)]] StructuredBuffer<uint> illumination;
[[vk::binding(2,0)]] RWTexture2D<uint> outputImage;

[shader("raygeneration")]
void sampleGrid() {
    uint2 pixel = DispatchRaysIndex().xy;
    uint2 size = DispatchRaysDimensions().xy;
    RayDesc ray;
    ray.Origin = float3((float2(pixel) + float2(0.25,0.5)) / float2(size), 0);
    ray.Direction = float3(0,0,1);
    ray.TMin = 0;
    ray.TMax = 8;
    SurfaceHit hit;
    hit.result = 0;
    TraceRay(scene, RAY_FLAG_NONE, 1, 0, 0, 0, ray, hit);
    uint cell = pixel.x / 4 + pixel.y / 4 * (size.x / 4);
    bool valid = hit.result.x == 17 && hit.result.y / 2 == cell && hit.result.w == 0;
    uint z = valid ? uint(round(32.0 * asfloat(hit.result.z))) : 0u;
    outputImage[pixel] = (z << 24) | illumination[pixel.x + size.x * pixel.y];
}
