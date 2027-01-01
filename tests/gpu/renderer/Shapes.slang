// All geometry is addressed explicitly. There is no camera or scene layout.
[shader("vertex")]
float4 triangleVS(uint index : SV_VertexID) : SV_Position {
    const float2 points[3]={float2(-.75,-.75),float2(.75,-.75),float2(0,.75)};
    return float4(points[index],.5,1);
}

[shader("fragment")]
float4 solid() : SV_Target0 {
    return float4(1,0,0,1);
}

[shader("vertex")]
float4 screen(uint index : SV_VertexID) : SV_Position {
    return float4(float2(index==1?3:-1, index==2?3:-1),0,1);
}

[[vk::binding(0,0)]] Texture2D<float4> inputColor;
[[vk::binding(1,0)]] StructuredBuffer<float4> discardedGuide;
struct Samples { float4 color,guide; };
Samples fetch(int2 p) {
    Samples s;
    s.color=inputColor.Load(int3(p,0));
    s.guide=discardedGuide[p.x];
    return s;
}
[shader("fragment")]
float4 invert(float4 p: SV_Position) : SV_Target0 {
    // Reflection can mark discardedGuide used even though the module has
    // eliminated its only read. It cannot be bound to the final shader.
    return float4(1-fetch(int2(p.xy)).color.rgb,1);
}
