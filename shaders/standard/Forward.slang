#include "Lighting.slangh"

[shader("vertex")]
Interpolants transformMesh(uint vertex:SV_VulkanVertexID,uint instance:SV_VulkanInstanceID,uint eye:SV_ViewID) {
    return projectVertex(geometry[vertex],previousGeometry[vertex].position.xyz,instance,eye);
}

[shader("fragment")]
void depthCoverage(Interpolants i) {
    sampleBase(i,materials[i.ids.x]);
}

float4 unlit(Interpolants i) {
    Parameters material=materials[i.ids.x];
    float4 base=sampleBase(i,material);
    return float4(base.rgb+material.emission.xyz,base.a);
}

[shader("fragment")]
float4 unlitColor(Interpolants i):SV_Target0 {
    return unlit(i);
}
[shader("fragment")]
WithId unlitId(Interpolants i) {
    return identify(i,unlit(i));
}
[shader("fragment")]
Guides unlitGuides(Interpolants i,uint eye:SV_ViewID) {
    Surface s=evaluateSurface(i,eye);
    return guides(i,s,compose(s,s.albedo));
}

[shader("fragment")]
float4 litColor(Interpolants i,uint eye:SV_ViewID):SV_Target0 {
    return illuminate(evaluateSurface(i,eye),MetallicRoughness());
}
[shader("fragment")]
WithId litId(Interpolants i,uint eye:SV_ViewID) {
    return identify(i,illuminate(evaluateSurface(i,eye),MetallicRoughness()));
}
[shader("fragment")]
Guides litGuides(Interpolants i,uint eye:SV_ViewID) {
    Surface s=evaluateSurface(i,eye);
    return guides(i,s,illuminate(s,MetallicRoughness()));
}
