#include "../../../../shaders/standard/RayCoverage.slangh"

[[vk::binding(0,0)]] RaytracingAccelerationStructure world;
[[vk::binding(1,0)]] [[vk::image_format("r32ui")]] RWTexture2DArray<uint> hits;
[[vk::binding(2,0)]] StructuredBuffer<GeometryVertex> geometry;
[[vk::binding(3,0)]] StructuredBuffer<uint> triangles;
[[vk::binding(4,0)]] StructuredBuffer<Instance> instances;
[[vk::binding(5,0)]] StructuredBuffer<Parameters> materials;
[[vk::binding(6,0)]] Texture2D<float4> baseMap;
[[vk::binding(7,0)]] SamplerState materialSampler;
[[vk::binding(8,0)]] StructuredBuffer<Camera> views;

struct Pick { uint id; };
RayDesc orthographic(uint3 pixel) {
    uint width,height,layers;
    hits.GetDimensions(width,height,layers);
    Projection camera=views[pixel.z].current;
    float2 clip=(pixel.xy+.5)*2./float2(width,height)-1.;
    RayDesc ray;
    ray.Origin=float3(clip-float2(camera.x.w,camera.y.w),0);
    ray.Direction=float3(0,0,1);
    ray.TMin=0;
    ray.TMax=1;
    return ray;
}
bool hole(uint instance,uint primitive,float2 bary) {
    Instance item=instances[instance];
    uint first=primitive*3;
    float2 uv=triangleUV(geometry[triangles[first]],geometry[triangles[first+1]],geometry[triangles[first+2]],bary);
    return rejectHit(baseMap,materialSampler,uv,0,materials[item.ids.x],item.tint);
}
[shader("raygeneration")]
void pickSurface() {
    uint3 pixel=DispatchRaysIndex();
    Pick payload;
    payload.id=0;
    TraceRay(world,RAY_FLAG_NONE,255,0,0,0,orthographic(pixel),payload);
    hits[pixel]=payload.id;
}
[shader("anyhit")]
void maskSurface(inout Pick payload,BuiltInTriangleIntersectionAttributes attr) {
    if(hole(InstanceIndex(),PrimitiveIndex(),attr.barycentrics))IgnoreHit();
}
[shader("closesthit")]
void found(inout Pick payload,BuiltInTriangleIntersectionAttributes attr) {
    payload.id=InstanceID();
}
[shader("miss")]
void absent(inout Pick payload) {
    payload.id=0;
}
[shader("compute")]
[numthreads(8,8,1)]
void inlinePick(uint3 pixel:SV_DispatchThreadID) {
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(world,RAY_FLAG_NONE,255,orthographic(pixel));
    while(query.Proceed()) {
        if(query.CandidateType()==CANDIDATE_NON_OPAQUE_TRIANGLE&&
           !hole(query.CandidateInstanceIndex(),query.CandidatePrimitiveIndex(),query.CandidateTriangleBarycentrics()))
            query.CommitNonOpaqueTriangleHit();
    }
    hits[pixel]=query.CommittedStatus()==COMMITTED_TRIANGLE_HIT?query.CommittedInstanceID():0;
}
