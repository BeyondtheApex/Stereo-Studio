#include "core.slang"
struct Screen {
    float4 p:SV_Position;
    float2 uv:TEXCOORD0;
    nointerpolation uint eye:TEXCOORD1;
};
[shader("vertex")]
Screen fullscreen(uint id:SV_VulkanVertexID,uint eye:SV_ViewID){
    Screen v;
    v.uv=float2((id<<1)&2,id&2);
    v.p=float4(v.uv*2-1,0,1);
    v.eye=eye;
    return v;
}
float3 src(float2 uv,uint eye){return linearScene.SampleLevel(screenSampler,float3(uv,eye),0).rgb;}
float3 curve(float3 x){return saturate((x*(2.51*x+.03))/(x*(2.43*x+.59)+.14));}
float3 blurHighlights(float2 uv,uint eye,float2 texel){
    float3 high=0;
    [unroll]for(int j=0;j<6;++j){
        float t=float(j)*1.04719755;
        high+=max(src(uv+texel*float2(cos(t),sin(t))*((j%2!=0)?3.5:8.5),eye)-.89,0);
    }
    return high/6;
}
float3 optical(float2 uv,uint eye,float z,float2 texel,float3 c){
    if(world.lens.y<.01)return c;
    float coc=saturate(abs(z-world.lens.x)/max(z,.15)*1.6)*world.lens.y;
    if(coc<.18)return c;
    float weight=1.;
    [unroll]for(int k=0;k<12;k++){
        float a=k*2.3999632;
        float2 xy=uv+texel*sqrt((k+1.)/12)*coc*float2(cos(a),sin(a));
        int2 pi=int2(clamp(xy*world.info.xy,0.,world.info.xy-1.));
        float sampleZ=linearDepth(zBuffer.Load(int4(pi,eye,0)));
        float w=sampleZ<z-.12?.08:1;
        c+=src(xy,eye)*w;weight+=w;
    }
    return c/weight;
}
float outline(int2 p,uint eye,float z) {
    int2 m=int2(world.info.xy)-1;
    float a=linearDepth(zBuffer.Load(int4(clamp(p+int2(1,0),0,m),eye,0)));
    float b=linearDepth(zBuffer.Load(int4(clamp(p+int2(0,1),0,m),eye,0)));
    return smoothstep(.013,.085,max(abs(z-a),abs(z-b))/max(z,.15));
}
#include "style/finish.slang"
[shader("fragment")]
float4 develop(Screen input):SV_Target {
    float2 uv=input.uv,texel=1./world.info.xy;
    int2 p=int2(input.p.xy);
    uint eye=input.eye;
    float z=linearDepth(zBuffer.Load(int4(p,eye,0)));
    float3 base=optical(uv,eye,z,texel,src(uv,eye));
    float3 c=curve(base*exp2(world.look.x));
    [unroll]for(uint j=0;j<8;j++){
        if(j>=world.flags.w)break;
        uint action=world.operations[j>>2][j&3];
        switch(action) {
        case 1:
            if(world.film.y>.001)c+=world.film.y*min(blurHighlights(uv,eye,texel),2.);
            break;
        case 2:
            c*=float3(1+.13*world.look.w,1.,1-.13*world.look.w);
            c=lerp(float3(luminance(c)),c,world.look.z);
            c=(c-.28)*world.look.y+.28;
            break;
        case 3: {
            float2 d=uv-.5;
            c*=1-world.film.x*smoothstep(.03,.53,dot(d,d));
            c+=(hash21(float2(p)+floor(world.film.w*24))-.5)*world.film.z;
            break;
        }
        case 4: if(world.flags.z==2)c*=1-.86*outline(p,eye,z);break;
        case 5:c=customFinish(c,uv,eye,world.film.w,world.flags.z,world.info.w);break;
        case 6:c=float3(luminance(c));break;
        }
    }
    c=linearToSrgb(saturate(c));
    // Develop constants carry the temporal gain and the valid physical lanes.
    float history=draw.base.x;
    if(history>.0001 && (draw.flags.w&(1u<<eye))!=0){
        float3 old=pastColor.SampleLevel(screenSampler,float3(uv,eye),0).rgb;
        float dist=length(old-c);
        c=lerp(c,old,history*(1-smoothstep(.035,.12,dist)));
    }
    return float4(c,1);
}
float3 screenColor(float2 uv,uint eye){return monitor.SampleLevel(screenSampler,float3(uv,eye),0).rgb;}
[shader("fragment")]
float4 present(Screen input):SV_Target{
    uint mode=draw.flags.y;
    float2 uv=input.uv;
    float3 c;
    if(draw.flags.w!=0)c=screenColor(uv,mode);
    else if(mode==2)c=screenColor(float2(frac(uv.x*2),uv.y),uv.x>=.5?1:0);
    else if(mode==3) c=float3(screenColor(uv,0).x,screenColor(uv,1).yz);
    else c=screenColor(uv,mode==4?input.eye:mode);
    if(draw.flags.z>0)c=srgbToLinear(c);
    return float4(c,1);
}
