[shader("vertex")]
float4 vert(uint vertex : SV_VulkanVertexID) : SV_Position {
    float2 p=float2((vertex << 1) & 2, vertex & 2);
    return float4(p*2.0 - 1.0, 0.0, 1.0);
}
[shader("fragment")]
float4 frag(uint eye : SV_ViewID) : SV_Target {
    return eye==0 ? float4(1,0,0,1) : float4(0,1,0,1);
}
