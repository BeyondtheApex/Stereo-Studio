[shader("vertex")]
float4 screen(uint i: SV_VertexID) : SV_Position {
    return float4(float2(i==1?3:-1,i==2?3:-1),0,1);
}
[shader("fragment")]
float4 scene(float4 p: SV_Position) : SV_Target0 {
    return float4(float3(uint(p.x)%127,uint(p.y)%119,13)/255,1);
}
[[vk::binding(0,0)]] Texture2D<float4> filtered;
[[vk::binding(1,0)]] StructuredBuffer<uint> stats;
[shader("fragment")]
float4 compose(float4 p: SV_Position) : SV_Target0 {
    float4 pixel=filtered.Load(int3(int2(p.xy),0));
    return float4(pixel.rg,float(stats[1]&255u)/255,pixel.a);
}
