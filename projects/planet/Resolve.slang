#include "Common.slangh"
[[vk::binding(1)]] Texture2D<float4> current;
[[vk::binding(2)]] Texture2D<float2> motion;
[[vk::binding(3)]] Texture2D<float4> history;
[[vk::binding(4)]] SamplerState bilinear;
[[vk::binding(5)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> resolved;

// Nine bilinear taps reconstruct a separable Catmull-Rom history. Only
// colour can use the negative lobes. Depth always uses the central sample.
float4 reconstruct(float2 uv){
    float2 position=uv*frame[0].xy;
    float2 centre=floor(position-.5)+.5;
    float2 f=position-centre;
    float2 a=-.5*f*(1.-f)*(1.-f);
    float2 b=1.+f*f*(-2.5+1.5*f);
    float2 c=f*(.5+f*(2.-1.5*f));
    float2 d=-.5*f*f*(1.-f);
    float2 weights[3]={a,b+c,d};
    float2 coords[3]={centre-1.,centre+c/(b+c),centre+2.};
    float4 result=0.;
    [unroll]for(int i=0;i<3;i++)[unroll]for(int j=0;j<3;j++){
        float2 at=float2(coords[i].x,coords[j].y)*frame[0].zw;
        float4 sample=history.SampleLevel(bilinear,at,0.);
        result.rgb+=sample.rgb*weights[i].x*weights[j].y;
        if(i==1&&j==1)result.w=sample.w;
    }
    return result;
}
[shader("compute")]
[numthreads(8,8,1)]
void accumulate(uint3 id:SV_DispatchThreadID){
    uint2 p=id.xy;
    if(any(p>=uint2(frame[0].xy)))return;
    float4 sample=current[p];
    float2 v=motion[p];
    float2 uv=(float2(p)+.5)*frame[0].zw+v;
    if(any(uv<0.)||any(uv>1.)||disabled(1)||frame[3].x>.5){
        resolved[p]=sample;
        return;
    }
    float4 old=reconstruct(uv);
    bool rig=sample.w>=0.;
    float3 mean=0.,second=0.,low=sample.rgb,high=low;
    [unroll]for(int i=-1;i<=1;i++)[unroll]for(int j=-1;j<=1;j++){
        int2 other=clamp(int2(p)+int2(i,j),int2(0),int2(frame[0].xy)-1);
        float3 q=current[other].rgb;
        mean+=q;second+=q*q;low=min(low,q);high=max(high,q);
    }
    mean/=9.;
    float3 sigma=sqrt(abs(second/9.-mean*mean));
    float speed=length(v*frame[0].xy);
    float moving=ramp(.65,17.,speed);
    float3 span=(rig?1.62:2.07)*sigma+(rig?.011:.018);
    float3 base=clamp(old.rgb,max(max(0.,low-.012),mean-span),min(high+.012,mean+span));
    float trust=rig?.89-.12*moving:.91-.24*moving;
    trust*=ramp(rig?.55:1.34,rig?.09:.23,abs(old.w-sample.w));
    // Reject stale radiance locally. Distant sheet lightning must not
    // reset the history of the other side of the planet or the station.
    if(!disabled(8)&&max(burst(),frame[19].w)>.001){
        float change=abs(lum(sample.rgb)-lum(old.rgb));
        trust*=1.-ramp(.009,.087,change);
    }
    if(old.w*sample.w<=0.)trust=0.;
    resolved[p]=float4(lerp(sample.rgb,base,trust),sample.w);
}
