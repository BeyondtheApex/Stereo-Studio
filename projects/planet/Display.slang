#include "Common.slangh"
[[vk::binding(1)]] Texture2D<float4> color;
[[vk::binding(2)]] SamplerState bilinear;
[[vk::binding(3)]] Texture2D<float4> glow;
[[vk::binding(4)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> small;
[[vk::binding(5)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> display;
[[vk::binding(6)]] Texture2D<float4> drops;
[[vk::binding(7)]] Texture2D<float4> glass;
struct Post {uint eye;};
[[vk::push_constant]] ConstantBuffer<Post> post;

[shader("compute")]
[numthreads(8,8,1)]
void bloom(uint3 id:SV_DispatchThreadID){
    uint w,h;small.GetDimensions(w,h);
    if(any(id.xy>=uint2(w,h)))return;
    float3 light=0.;
    [unroll]for(uint k=0;k<4;k++){
        float2 uv=(float2(id.xy)+float2(k%2,k/2)*.5+.25)/float2(w,h);
        float3 c=color.SampleLevel(bilinear,uv,0.).rgb;
        light+=c*ramp(.6,2.2,max3(c));
    }
    small[id.xy]=float4(.25*light,1.);
}
#include "Water.slangh"
float3 tone(float3 x){
    const float3x3 inputMatrix=float3x3(.59719,.35458,.04823,.076,.90834,.01566,.0284,.13383,.83777);
    const float3x3 outputMatrix=float3x3(1.60475,-.53108,-.07367,-.10208,1.10813,-.00605,-.00327,-.07276,1.07602);
    float3 v=mul(inputMatrix,x);
    v=(v*(v+.0245786)-.000090537)/(v*(.983729*v+.432951)+.238081);
    return saturate(mul(outputMatrix,v));
}
float3 srgb(float3 v){return select(v<.0031308,v*12.92,1.055*pow(v,1./2.4)-.055);}
[shader("compute")]
[numthreads(8,8,1)]
void finish(uint3 id:SV_DispatchThreadID){
    uint2 p=id.xy;
    if(any(p>=uint2(frame[0].xy)))return;
    float2 uv=(float2(p)+.5)*frame[0].zw;
    float3 c=color[p].rgb;
    float3 glowLight=0.;
    [unroll]for(int i=-2;i<=2;i++)[unroll]for(int j=-2;j<=2;j++){
        float2 q=uv+float2(i,j)*frame[0].zw*4.;
        glowLight+=glow.SampleLevel(bilinear,q,0.).rgb*(3.-abs(i))*(3.-abs(j));
    }
    if(!disabled(256)){
        // A broad, low-energy skirt around the smaller glare kernel.
        float3 veil=0.;
        [unroll]for(int k=0;k<16;k++){
            float s,co;sincos(2.39996*k,s,co);
            float2 off=float2(co,s)*sqrt(float(k)+.5)*.008*frame[0].y;
            veil+=glow.SampleLevel(bilinear,uv+off*frame[0].zw,0.).rgb;
        }
        c+=glowLight*(.07/81.)+veil*(.026/16.);
    }
    c+=drops[p].rgb;
    c=lensWater(uv,c,post.eye);
    float2 q=uv-.5;
    float exposure=1.02+1.07*ramp(.061,-.08,frame[29].w)+.19*precipitation();
    c*=exposure*(1.-.44*dot(q,q));
    float3 rgb=tone(c);
    rgb=lerp(lum(rgb).xxx,rgb,1.01);
    float dither=interleaved(p)-.5;
    display[p]=float4(srgb(saturate(rgb))+dither/255.,1.);
}
