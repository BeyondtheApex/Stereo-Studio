#include "../../../../shaders/standard/Records.slangh"

[[vk::binding(0,0)]] StructuredBuffer<GeometryVertex> bindPose;
[[vk::binding(1,0)]] StructuredBuffer<Affine> joints;
[[vk::binding(2,0)]] RWStructuredBuffer<GeometryVertex> result;

// A strip skinned to the lower and upper joints, with UV.y as the blend.
[shader("compute")]
[numthreads(10,1,1)]
void skin(uint3 id:SV_DispatchThreadID) {
    GeometryVertex vertex = bindPose[id.x];
    float3 p = vertex.position.xyz;
    vertex.position.xyz = lerp(joints[0].transform(p,1), joints[1].transform(p,1), vertex.uv.y);
    result[id.x] = vertex;
}

[[vk::binding(3,0)]] StructuredBuffer<GeometryVertex> geometry;
[[vk::binding(4,0)]] StructuredBuffer<Instance> instances;
[[vk::binding(5,0)]] StructuredBuffer<Parameters> materials;

struct Fragment {
    float4 position : SV_Position;
    float3 world : TEXCOORD0;
    nointerpolation uint2 ids : TEXCOORD1;
};
[shader("vertex")]
Fragment project(uint vertex:SV_VulkanVertexID, uint row:SV_VulkanInstanceID) {
    Fragment value;
    value.world = instances[row].current.transform(geometry[vertex].position.xyz,1);
    value.position = float4(value.world,1);
    value.ids = instances[row].ids.xy;
    return value;
}
[shader("fragment")]
float4 raster(Fragment f) : SV_Target0 {
    return float4(float(f.ids.y*16) + materials[f.ids.x].base.x, f.world);
}

[[vk::binding(6,0)]] RaytracingAccelerationStructure world;
[[vk::binding(7,0)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> hits;
[shader("compute")]
[numthreads(8,8,1)]
void inspectSurface(uint3 id:SV_DispatchThreadID) {
    uint w,h;
    hits.GetDimensions(w,h);
    RayDesc ray;
    ray.Origin = float3((id.xy + .5)*2/float2(w,h)-1,0);
    ray.Direction = float3(0,0,1);
    ray.TMin = 0;
    ray.TMax = 1;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(world,RAY_FLAG_NONE,255,ray);
    while (query.Proceed()) {}
    float4 value = 0;
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        Instance item = instances[query.CommittedInstanceIndex()];
        value = float4(float(query.CommittedInstanceID()*16) + materials[item.ids.x].base.x,
                       ray.Origin + ray.Direction * query.CommittedRayT());
    }
    hits[id.xy] = value;
}
