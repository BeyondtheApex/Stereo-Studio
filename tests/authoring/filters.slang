#include "style/Inputs.slangh"

float selectLight(RasterPoint point, uniform LinearImage light, uniform DepthImage depth) {
    return saturate(depth.sample(point.uv)*.125+luminance(light.sample(point.uv))*.01);
}

float3 tintLight(RasterPoint point, uniform LinearImage rgb, uniform MaskImage mask, uniform float power) {
    return rgb.sample(point.uv)*lerp(float3(1,.46,.25),float3(.34,.79,1),mask.sample(point.uv))*power;
}

float blurMask(RasterPoint point, uniform MaskImage m) {
    return .5*(m.sample(point.uv)+m.sample(point.uv+1.0/m.size));
}

float4 eyeField(RasterPoint point, uniform LinearImage src, uniform SurfaceDepth scene) {
    float3 p=scene.positionAt(point.uv);
    float3 n=scene.normalAt(point.uv);
    return float4(.125+.5*point.eye,point.size/1024.,all(isfinite(p+n))?1.:0.);
}

float3 unpackField(RasterPoint point, uniform FieldImage a) {
    float4 value=a.sample(point.uv);
    return value.rgb*value.a;
}

float3 blendLight(RasterPoint point, uniform LinearImage a, uniform LinearImage b, uniform MaskImage s) {
    return lerp(a.sample(point.uv),b.sample(point.uv),saturate(s.sample(point.uv)));
}
