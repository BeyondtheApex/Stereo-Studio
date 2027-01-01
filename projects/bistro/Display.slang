#include "Scene.slangh"
[[vk::binding(8)]] Texture2D<float4> color;
[[vk::binding(9)]] Texture2D<float4> glow;
[[vk::binding(10)]] SamplerState bilinear;
[[vk::binding(11)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> down;
[[vk::binding(12)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> display;

[shader("compute")]
[numthreads(8,8,1)]
void bright(uint3 id:SV_DispatchThreadID){
    uint2 p=id.xy;uint w,h;down.GetDimensions(w,h);
    if(any(p>=uint2(w,h)))return;
    float3 sum=0;
    [unroll] for(int i=0;i<4;i++){
        float2 uv=(float2(p)+float2(i%2,i/2)*.5+.25)/float2(w,h);
        float3 c=color.SampleLevel(bilinear,uv,0).rgb;
        sum+=c*saturate((luma(c)-.65)*.7);
    }
    down[p]=float4(sum*.25,1);
}
float3 tonemap(float3 c){
    // ACES fitted rational curve in the ACES working primaries.
    const float3x3 into=float3x3(.59719,.35458,.04823,.076,.90834,.01566,.0284,.13383,.83777);
    const float3x3 back=float3x3(1.60475,-.53108,-.07367,-.10208,1.10813,-.00605,-.00327,-.07276,1.07602);
    float3 x=mul(into,c);
    x=(x*(x+.0245786)-.000090537)/(x*(.983729*x+.432951)+.238081);
    return saturate(mul(back,x));
}
float3 srgb(float3 x){return select(x<.0031308,x*12.92,1.055*pow(x,1./2.4)-.055);}
[shader("compute")]
[numthreads(8,8,1)]
void finish(uint3 id:SV_DispatchThreadID){
    uint2 p=id.xy;uint w,h;display.GetDimensions(w,h);
    if(any(p>=uint2(w,h)))return;
    float2 uv=(float2(p)+.5)/float2(w,h);
    float3 c=color[p].rgb;
    if(enabled(BLOOM)){
        float3 bloom=0;
        [unroll] for(int y=-2;y<=2;y++)[unroll] for(int x=-2;x<=2;x++){
            float2 q=uv+float2(x,y)*6./float2(w,h);
            bloom+=glow.SampleLevel(bilinear,q,0).rgb*(3-abs(x))*(3-abs(y));
        }
        c+=bloom*(.055/81.);
    }
    float2 d=uv-.5;
    c*=frame[3].w*(1.-.42*dot(d,d));
    // Keep the same white point and exposure through the doorway.
    // A luminance-dependent toe preserves chromaticity in the shadows.
    if(enabled(FILM))c*=1.+1.38/(1.+5.5*luma(c));
    c=tonemap(c);
    float noise=frac(52.982*frac(dot(float2(p),float2(.06711056,.00583715))))-.5;
    display[p]=float4(srgb(c)+noise/255.,1);
}
