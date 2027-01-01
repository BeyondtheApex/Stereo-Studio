#include "core.slang"

// Shares the pose used by surfaceVertex. This shader is bound
// only for ranges with an image material. Radiance stays linear until the
// consumer's own processing and display stages.
[[vk::binding(20,0)]] Texture2DArray<float4> sourceImage;
[[vk::binding(23,0)]] SamplerState sourceSampler;

[shader("fragment")]
float4 emissionPixel(float2 uv : TEXCOORD0) : SV_Target {
    return float4(sourceImage.SampleLevel(sourceSampler,float3(uv,draw.flags.y),0.).rgb,1.);
}
