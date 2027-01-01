#include "../Geometry.slangh"

[[vk::binding(12,0)]] StructuredBuffer<uint2> visible;
[shader("vertex")]
Interpolants transformVisible(uint vertex:SV_VulkanVertexID,uint instance:SV_VulkanInstanceID,uint eye:SV_ViewID) {
    uint2 source=visible[instance];
    Interpolants result=projectVertex(geometry[vertex],previousGeometry[vertex].position.xyz,source.x,eye);
    if((source.y&(1u<<eye))==0)result.position=float4(2,2,2,1);
    return result;
}
