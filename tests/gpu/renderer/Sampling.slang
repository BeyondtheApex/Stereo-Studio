[shader("vertex")]
float4 halfDepth(uint id : SV_VulkanVertexID) : SV_Position {
    return float4(id==1?3:-1,id==2?3:-1,.5,1);
}

[shader("fragment")]
void writeDepth() {}

[[vk::binding(0,0)]] Texture2D<float4> palette;
[[vk::binding(1,0)]] Texture2D<float> depthMap;
[[vk::binding(2,0)]] SamplerState pointClamp;
[[vk::binding(3,0)]] SamplerState linearClamp;
[[vk::binding(4,0)]] SamplerState wrapped;
[[vk::binding(5,0)]] SamplerComparisonState compareDepth;

[shader("fragment")]
float4 probe() : SV_Target0 {
    float2 at=float2(.375,.5);
    return float4(palette.SampleLevel(pointClamp,at,0).r,
                  palette.SampleLevel(linearClamp,at,0).r,
                  palette.SampleLevel(wrapped,float2(1.25,.5),0).r,
                  depthMap.SampleCmpLevelZero(compareDepth,at,.5)-
                  depthMap.SampleCmpLevelZero(compareDepth,at,.75));
}
