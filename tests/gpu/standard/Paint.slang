#include "../../../shaders/standard/Lighting.slangh"

[[vk::binding(12,0)]] RWStructuredBuffer<GeometryVertex> deformed;
[shader("compute")]
[numthreads(8,1,1)]
void deform(uint index:SV_DispatchThreadID) {
    if(index>=4)return;
    GeometryVertex v=geometry[index];
    v.position.x+=.25;
    deformed[index]=v;
}

// A project-local lighting response with a hard terminator. The renderer and
// the standard library have no switch for this style.
struct Poster : ILightResponse {
    float3 evaluate(Surface s,Incident light) {
        float front=step(s.custom.x,dot(s.normal,light.direction));
        return s.albedo*lerp(.0625,.75,front);
    }
};

[shader("fragment")]
Guides posterGuides(Interpolants i,uint eye:SV_ViewID) {
    Surface surface=evaluateSurface(i,eye);
    return guides(i,surface,illuminate(surface,Poster()));
}

[shader("fragment")]
float4 posterColor(Interpolants i,uint eye:SV_ViewID):SV_Target0 {
    return illuminate(evaluateSurface(i,eye),Poster());
}

// Every pass binds this same entry, including depth-only and shadow draws.
// Previous geometry is displaced independently before projecting motion.
[shader("vertex")]
Interpolants displaced(uint vertex:SV_VulkanVertexID,uint instance:SV_VulkanInstanceID,uint eye:SV_ViewID) {
    GeometryVertex v=geometry[vertex];
    float3 previous=previousGeometry[vertex].position.xyz;
    v.position.x+=.125;
    return projectVertex(v,previous,instance,eye);
}
