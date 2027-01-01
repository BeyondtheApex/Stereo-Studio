#include "style/Inputs.slangh"

// Repeated edge pixels and a deterministic accumulation order. The binding
// specializes the active prefix, so no texture reads occur for padding.
float3 pointSpreadRGB(RasterPoint point, uniform LinearImage source,
        uniform float3 taps[64], uniform uint count, uniform bool nearestEven) {
    precise float3 light=float3(0.);
    [ForceUnroll] for(uint i=0;i<64;++i){
        if(i<count)light+=source.load(point.pixel+taps[i].xy)*taps[i].z;
    }
    if(!nearestEven)return light;

    // Attachments may round either way. Feed an exactly representable
    // value when requested. Half subnormal spacing is 2^-24.
    uint3 signBits=asuint(light)&0x80000000u;
    uint3 mag=asuint(light)&0x7fffffffu;
    uint3 even=(mag+0xfffu+((mag>>13u)&1u))&0xffffe000u;
    float3 major=asfloat(signBits|even);
    float3 scaled=min(abs(light),0.00006103515625)*16777216.;
    float3 base=floor(scaled);
    float3 rest=scaled-base;
    float3 tie=float3(uint3(base)&1u);
    float3 up=select(rest==.5,tie,select(rest>.5,float3(1.),float3(0.)));
    float3 minor=asfloat(signBits|asuint((base+up)/16777216.));
    float3 quantized=select(mag<0x38800000u,minor,major);
    return select(mag>=0x7f800000u,light,quantized);
}
