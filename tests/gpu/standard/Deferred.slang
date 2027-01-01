#include "../../../shaders/standard/Lighting.slangh"
#include "../../../shaders/standard/Panorama.slangh"

[[vk::binding(14,0)]] Texture2D<float4> environmentMap;
[[vk::binding(15,0)]] SamplerState environmentSampler;

// A project-specific G-buffer. Normal is reused for shading and motion
// survives the forward overlay. This graph needs no material or ID output.
struct Pair {
    float4 color:SV_Target0;
    float4 normal:SV_Target1;
    float4 motion:SV_Target2;
};
Pair outputs(Interpolants i,Surface s,float4 color) {
    Guides g=guides(i,s,color);
    Pair result={g.color,g.normal,g.motion};
    return result;
}
float3 response(float3 albedo,float3 worldNormal) {
    FrameLight frame=lighting[0];
    float nl=saturate(dot(worldNormal,normalize(frame.sun.xyz)));
    float3 indirect=panoramaRadiance(environmentMap,environmentSampler,worldNormal,0.)*frame.ambient.rgb;
    return albedo*(indirect+frame.radiance.rgb*(frame.radiance.a*nl));
}
[shader("fragment")]
Pair attributes(Interpolants i,uint eye:SV_ViewID) {
    Surface s=evaluateSurface(i,eye);
    return outputs(i,s,float4(s.albedo*s.occlusion,s.coverage));
}
[shader("fragment")]
Pair directShade(Interpolants i,uint eye:SV_ViewID) {
    Surface s=evaluateSurface(i,eye);
    return outputs(i,s,float4(response(s.albedo*s.occlusion,s.normal),s.coverage));
}

[[vk::binding(12,0)]] Texture2DArray<float4> albedo;
[[vk::binding(13,0)]] Texture2DArray<float4> worldNormal;
[shader("fragment")]
float4 resolveLighting(float4 p:SV_Position,nointerpolation uint eye:TEXCOORD0):SV_Target0 {
    int4 pixel=int4(int2(p.xy),eye,0);
    float4 base=albedo.Load(pixel);
    float4 n=worldNormal.Load(pixel);
    if(n.w==0.)return base;
    return float4(response(base.rgb,n.xyz),base.a);
}

// Per-material emissive radiance cannot be recovered from this G-buffer.
[shader("fragment")]
Pair emissiveShade(Interpolants i,uint eye:SV_ViewID) {
    Surface s=evaluateSurface(i,eye);
    return outputs(i,s,compose(s,.5*s.albedo));
}

[shader("fragment")]
float4 probePanorama(float4 p:SV_Position,nointerpolation uint eye:TEXCOORD0):SV_Target0 {
    float3 axes[6]={float3(0,0,-1),float3(1,0,0),float3(-1,0,0),
                    float3(0,0,1),float3(0,1,0),float3(0,-1,0)};
    return float4(panoramaRadiance(environmentMap,environmentSampler,axes[eye==0?uint(p.x):5u-uint(p.x)],0.),1.);
}
