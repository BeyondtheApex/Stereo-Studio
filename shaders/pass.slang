// Standard library input bindings for a fullscreen fragment entry.
#define STUDIO_FILTER 1
#include "core.slang"

struct Screen {
    float4 p:SV_Position;
    float2 uv:TEXCOORD0;
    nointerpolation uint eye:TEXCOORD1;
};
[[vk::binding(20,0)]] Texture2DArray<float4> passA;
[[vk::binding(21,0)]] Texture2DArray<float4> passB;
[[vk::binding(22,0)]] Texture2DArray<float4> passC;
[[vk::binding(23,0)]] SamplerState screenClamp;

#include "style/Inputs.slangh"
#include "style/Depth.slangh"

SurfaceDepth styleScene(uint eye) {
    return SurfaceDepth(styleDepth(eye),world.inverseVP[eye],world.eyes[eye].xyz);
}
LensView styleLens(uint eye) {
    return LensView(world.eyes[eye].xyz,world.lens.x,world.lens.w);
}
#define STUDIO_INPUT_A(T,eye) T(passA,screenClamp,draw.base.zw,eye)
#define STUDIO_INPUT_B(T,eye) T(passB,screenClamp,draw.surface.xy,eye)
#define STUDIO_INPUT_C(T,eye) T(passC,screenClamp,draw.surface.zw,eye)

float2 outputSize() { return draw.base.xy; }
float2 viewSize() { return world.info.xy; }
float4x4 filterProjection(uint eye) { return world.eyeVP[eye]; }

RasterPoint rasterPoint(Screen v) {
    RasterPoint point={v.uv,floor(v.p.xy),v.eye,world.film.w};
    return point;
}

float4 packOutput(float3 rgb) { return float4(rgb,1.); }
float4 packOutput(float mask) { return float4(mask,0.,0.,1.); }
float4 packOutput(float4 field) { return field; }

// Each generated translation unit only names an entry and routes arguments.
#define STUDIO_RASTER(name,expression) \
    [shader("fragment")] \
    float4 name(Screen v):SV_Target0 { \
        RasterPoint point=rasterPoint(v); \
        return packOutput(expression); \
    }
