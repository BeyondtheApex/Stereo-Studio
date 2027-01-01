#include "sceneLayout.slangh"
[[vk::binding(0,0)]] ConstantBuffer<SceneData> world;
[[vk::binding(1,0)]] ByteAddressBuffer solved;
[[vk::binding(5,0)]] Texture2D<float> sunMap;
[[vk::binding(6,0)]] SamplerComparisonState shadowSample;

[[vk::binding(8,0)]] Texture2DArray<float> zBuffer;
[[vk::binding(9,0)]] SamplerState screenSampler;
#ifndef STUDIO_FILTER
[[vk::binding(7,0)]] Texture2DArray<float4> linearScene;
[[vk::binding(10,0)]] Texture2DArray<float4> monitor;
[[vk::binding(11,0)]] Texture2DArray<float4> pastColor;
#endif
[[vk::push_constant]] ConstantBuffer<Params> draw;
#include "style/Math.slangh"
float4 styleValue(uint slot) { return world.userValues[slot]; }
float3 linearToSrgb(float3 x){
    x=max(x,0);
    return lerp(12.92*x,1.055*pow(x,1/2.4)-.055,step(.0031308,x));
}
float3 srgbToLinear(float3 x){
    x=saturate(x);
    return lerp(x/12.92,pow((x+.055)/1.055,2.4),step(.04045,x));
}
float linearDepth(float z){
    return world.lens.z*world.lens.w/max(1e-5,world.lens.w-z*(world.lens.w-world.lens.z));
}
