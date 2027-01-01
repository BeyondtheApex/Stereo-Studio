#include "../../../../shaders/standard/Records.slangh"
#include "../../../../shaders/standard/Coverage.slangh"

[[vk::binding(0,0)]] StructuredBuffer<GeometryVertex> geometry;
[[vk::binding(1,0)]] StructuredBuffer<Parameters> materials;
[[vk::binding(2,0)]] Texture2D<float4> alphaMap;
[[vk::binding(3,0)]] RaytracingAccelerationStructure world;
[[vk::binding(4,0)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> output;
[[vk::binding(5,0)]] StructuredBuffer<Instance> instances;
struct Payload { float4 value; };
struct Tint { float2 uv; float base; float result; };
struct Surface { float2 uv; };

float2 leafUV(float2 p) { return (p + float2(.875,.75))/float2(.75,1.5); }
bool cover(float2 p) {
    uint2 texel = uint2(saturate(leafUV(p))*4);
    float4 base=modulateTexel(materials[0].base,alphaMap.Load(int3(min(texel,uint2(3)),0)));
    return !belowCutoff(base.a,materials[0].factors.w);
}
float evaluate(float2 uv,float base) { return base + .125*uv.x + .25*uv.y; }
[shader("vertex")]
float4 leafVertex(uint id:SV_VulkanVertexID):SV_Position {
    return geometry[id].position;
}
[shader("fragment")]
float4 leafFragment(float4 p:SV_Position):SV_Target0 {
    float2 point = p.xy*2.0/float2(96,48)-1;
    if(!cover(point)) discard;
    return float4(7,evaluate(leafUV(point),materials[0].base.x),.5,1);
}
RayDesc primary(float2 point) {
    RayDesc ray;
    ray.Origin=float3(point,0); ray.Direction=float3(0,0,1);
    ray.TMin=0; ray.TMax=1;
    return ray;
}

[shader("raygeneration")]
void light() {
    uint2 pixel=DispatchRaysIndex().xy;
    float2 uv=(float2(pixel)+.5)/float2(DispatchRaysDimensions().xy);
    Payload p;
    p.value=0;
    TraceRay(world,RAY_FLAG_NONE,3,0,0,0,primary(uv*2-1),p);
    output[pixel]=p.value;
}
[shader("miss")]
void sky(inout Payload p) { p.value=0; }
[shader("anyhit")]
void trim(inout Payload p,BuiltInTriangleIntersectionAttributes attr) {
    if(!cover(WorldRayOrigin().xy)) IgnoreHit();
}

[shader("callable")]
void tint(inout Tint data) {
    data.result=evaluate(data.uv,data.base);
}
float shade(float2 uv,float base) {
    Tint data;
    data.base=base; data.uv=uv; data.result=0;
    CallShader(0,data);
    return data.result;
}
float leafBase() {
    Instance item=instances[InstanceIndex()];
    return materials[item.ids.x].base.x;
}
float4 leaf(float result) { return float4(InstanceID(),result,RayTCurrent(),1); }
[shader("closesthit")]
void leafHit(inout Payload p,BuiltInTriangleIntersectionAttributes attr) {
    p.value=leaf(shade(leafUV(WorldRayOrigin().xy),leafBase()));
}
[shader("closesthit")]
void leafInline(inout Payload p,BuiltInTriangleIntersectionAttributes attr) {
    p.value=leaf(evaluate(leafUV(WorldRayOrigin().xy),leafBase()));
}

[shader("intersection")]
void sphere() {
    float2 q=ObjectRayOrigin().xy-float2(.5,0);
    float delta=.0625-dot(q,q);
    if(delta>0) {
        Surface attr;
        attr.uv=q*2+.5;
        ReportHit(.5-sqrt(delta),1,attr);
    }
}
float4 globe(float result) {
    // Project the leaf on the sphere with a secondary visibility ray. Mask 1
    // excludes the sphere itself, bounding the path at two trace levels.
    float2 x=WorldRayOrigin().xy-float2(1,0);
    Payload shadow;
    shadow.value=0;
    TraceRay(world,RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH,1,0,0,0,primary(x),shadow);
    return float4(InstanceID(),result,RayTCurrent(),shadow.value.w);
}
[shader("closesthit")]
void sphereHit(inout Payload p,Surface attr) { p.value=globe(shade(attr.uv,.25)); }
[shader("closesthit")]
void sphereInline(inout Payload p,Surface attr) { p.value=globe(evaluate(attr.uv,.25)); }
