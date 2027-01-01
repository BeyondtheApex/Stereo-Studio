[[vk::binding(0,0)]] StructuredBuffer<float4> spheres;
[[vk::binding(1,0)]] StructuredBuffer<float4> planes;

struct VertexOut {
    float4 position:SV_Position;
    float4 color:COLOR0;
};

[shader("vertex")]
VertexOut visibilityVertex(uint vertex:SV_VulkanVertexID, uint eye:SV_ViewID,
                           [[vk::location(0)]] uint2 visible:TEXCOORD0) {
    uint index=visible.x;
    float4 sphere=spheres[index];
    float2 corner=vertex==0 ? float2(-1,-1) : vertex==1 ? float2(1,-1) : float2(0,1);
    float4 point=float4(sphere.xy+corner*sphere.w*0.7,sphere.z,1);
    VertexOut outVertex;
    // Orthographic fixture: two-unit width and height, one-unit depth.
    outVertex.position=float4(dot(planes[eye*6],point)-1,dot(planes[eye*6+2],point)-1,
                              dot(planes[eye*6+4],point),1);
    if((visible.y&(1u<<eye))==0)outVertex.position=float4(2,2,0,1);
    outVertex.color=float4(float((index%3)==0),float((index%3)==1),float((index%3)==2),0.5);
    return outVertex;
}

[shader("fragment")]
float4 visibilityFragment(VertexOut input):SV_Target {
    return input.color;
}
