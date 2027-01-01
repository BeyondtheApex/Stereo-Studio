#include "../../../../shaders/standard/Records.slangh"

[[vk::binding(0,0)]] StructuredBuffer<GeometryVertex> geometry;
[[vk::binding(1,0)]] StructuredBuffer<Camera> views;
[[vk::binding(2,0)]] StructuredBuffer<Parameters> materials;
[[vk::binding(6,0)]] StructuredBuffer<Instance> instances;

struct SurfaceVertex {
    float4 position : SV_Position;
    nointerpolation uint material : TEXCOORD0;
};
[shader("vertex")]
SurfaceVertex projectSurface(uint index : SV_VulkanVertexID, uint row : SV_VulkanInstanceID) {
    Instance item = instances[row];
    SurfaceVertex result;
    result.position = views[0].current.project(item.current.transform(geometry[index].position.xyz,1));
    result.material = item.ids.x;
    return result;
}

[shader("fragment")]
float4 guideSurface(SurfaceVertex input) : SV_Target0 {
    return materials[input.material].base;
}

struct Payload { float3 value; float cosine; };
[[vk::binding(3,0)]] RaytracingAccelerationStructure scene;
[[vk::binding(4,0)]] Texture2D<float4> previous;
[[vk::binding(5,0)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> contribution;

[shader("raygeneration")]
void integrate() {
    uint2 pixel = DispatchRaysIndex().xy;
    float2 uv = (float2(pixel) + 0.5) / float2(DispatchRaysDimensions().xy);
    RayDesc ray;
    ray.Origin = views[0].position.xyz + float3(2.0 * uv - 1.0,0);
    ray.Direction = float3(0,0,1);
    ray.TMin = 0;
    ray.TMax = 1;
    // Four cosine strata alternate in space. A full cycle integrates the
    // constant hemispherical source on a flat surface exactly.
    uint index = uint(previous.Load(int3(pixel,0)).a);
    uint stratum = (index + pixel.x + 2u * pixel.y) % 4u;
    Payload payload;
    payload.value = 0;
    payload.cosine = (float(stratum) + 0.5) * 0.25;
    TraceRay(scene, RAY_FLAG_NONE, 255, 0, 0, 0, ray, payload);
    contribution[pixel] = float4(payload.value,1);
}

[shader("closesthit")]
void shadeSurface(inout Payload payload, BuiltInTriangleIntersectionAttributes attributes) {
    Instance item = instances[InstanceIndex()];
    if (InstanceID() != item.ids.y) {
        payload.value = -1;
        return;
    }
    float3 n = item.current.normal(geometry[PrimitiveIndex()*3].normal.xyz);
    Parameters material = materials[item.ids.x];
    float c = payload.cosine;
    float3 light = float3(sqrt(1.0-c*c),0,-c);
    payload.value = material.emission.rgb + material.base.rgb * max(dot(n,light),0);
}

[shader("miss")]
void clearSky(inout Payload payload) {
    payload.value = 0;
}
