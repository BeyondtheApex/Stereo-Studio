// The camera integrates scene-linear samples, before the display look and
// before sensor noise. Each invocation owns exactly one pixel in one eye.
struct Integration {
    uint2 size;
    float weight;
    uint bits;
}
[[vk::push_constant]] ConstantBuffer<Integration> shutter;
[[vk::binding(0,0)]] Texture2DArray<float4> sampleHDR;
[[vk::binding(1,0)]] [[vk::image_format("rgba32f")]] RWTexture2DArray<float4> accumulated;
[[vk::binding(2,0)]] [[vk::image_format("rgba16f")]] RWTexture2DArray<float4> resultHDR;

// Image-store downconversion can truncate. Avoid a persistent dark bias on
// the sensor by presenting an exactly representable half value to the store.
// Normals use a tie-to-even increment on the retained LSB. The half
// subnormal grid is uniform with a spacing of 2^-24.
float4 roundedHalf(float4 value){
    uint4 raw=asuint(value);
    uint4 bits=raw&0x7fffffffu;
    uint4 rounded=(bits+0xfffu+((bits>>13u)&1u))&0xffffe000u;
    float4 normal=asfloat((raw&0x80000000u)|rounded);
    float4 small=round(clamp(value,-0.00006103515625,0.00006103515625)*16777216.)/16777216.;
    float4 finite=select(bits<0x38800000u,small,normal);
    return select(bits>=0x7f800000u,value,finite);
}
[shader("compute")]
[numthreads(8,8,1)]
void integrateExposure(uint3 p:SV_DispatchThreadID){
    if(any(p.xy>=shutter.size))return;
    float4 total=(shutter.bits&1u)!=0?float4(0):accumulated[p];
    if(shutter.weight>0)total+=shutter.weight*sampleHDR.Load(int4(p,0));
    if((shutter.bits&2u)!=0)resultHDR[p]=roundedHalf(total);
    else accumulated[p]=total;
}
