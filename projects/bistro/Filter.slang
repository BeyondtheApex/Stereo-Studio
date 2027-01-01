#include "Scene.slangh"
[[vk::binding(8)]] Texture2D<float4> direct;
[[vk::binding(9)]] Texture2D<float4> noisy;
[[vk::binding(10)]] Texture2D<float4> guide;
[[vk::binding(11)]] Texture2D<float2> velocity;
[[vk::binding(12)]] Texture2D<float4> prevGuide;
[[vk::binding(13)]] Texture2D<float4> prevLight;
[[vk::binding(14)]] Texture2D<float4> prevColor;
[[vk::binding(15)]] Texture2D<float4> filtered;
[[vk::binding(16)]] Texture2D<float4> current;
[[vk::binding(17)]] SamplerState bilinear;
[[vk::binding(18)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> history;
[[vk::binding(19)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> spatial;
[[vk::binding(20)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> resolved;

[[vk::binding(21)]] Texture2D<float4> glossy;
[[vk::binding(22)]] Texture2D<float4> prevGloss;
[[vk::binding(23)]] Texture2D<float4> filteredGloss;
[[vk::binding(24)]] Texture2D<float4> albedo;
[[vk::binding(25)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> glossHistory;

[[vk::binding(26)]] Texture2D<float2> prevMoments;
[[vk::binding(27)]] [[vk::image_format("rg16f")]] RWTexture2D<float2> moments;
[[vk::binding(28)]] Texture2D<float2> squares;
float2 previousPixel(int2 p){return p+.5+velocity[p]+frame[2].xy-frame[2].zw;}
int2 safe(int2 p){return clamp(p,int2(0),int2(frame[0].xy)-1);}
bool validHistory(float4 g,float4 last,float z){
    return abs(z-last.z)<.012+.009*z&&dot(unoct(g.xy),unoct(last.xy))>.82&&g.w*last.w>0;
}
bool accepted(int2 p,float2 old){
    if(frame[3].x<1||any(old<.5)||any(old>=frame[0].xy-.5))return false;
    return validHistory(guide[p],prevGuide[int2(old)],direct[p].w);
}
float3 lightClamp(float3 c){return clamp(c,0.,128.);}
[shader("compute")]
[numthreads(8,8,1)]
void reproject(uint3 id:SV_DispatchThreadID){
    int2 p=int2(id.xy);
    if(any(p>=frame[0].xy))return;
    float2 old=previousPixel(p);
    float4 g=guide[p],spec=glossy[p];
    float4 diffuse=noisy[p];
    float3 now=diffuse.rgb;
    // Fill a missing lobe only from the opposite parity. Reprojection
    // and history tests still run at full resolution, including disocclusions.
    bool missingDiffuse=diffuse.a==0;
    bool missingSpec=diffuse.a==2;
    if(missingDiffuse||missingSpec){
        float4 sum=0;
        float total=0;
        float3 n=unoct(g.xy);
        float f=missingDiffuse?10.:26.;
        [unroll] for(int k=0;k<4;k++){
            int2 q=safe(p+int2(k<2?(k==0?-1:1):0,k<2?0:(k==2?-1:1)));
            float4 other=guide[q];
            float weight=exp2(-abs(g.z-other.z)/(.01+.008*g.z)-f*(1-saturate(dot(n,unoct(other.xy)))));
            weight*=float(other.w>0&&any(q!=p));
            if(missingSpec)weight*=exp2(-abs(g.w-other.w)*10.);
            sum+=weight*(missingDiffuse?noisy[q]:glossy[q]);
            total+=weight;
        }
        if(missingDiffuse)now=sum.rgb/max(total,.0001);
        else spec=sum/max(total,.0001);
    }
    float4 acc=float4(now,1);
    float2 currentY=float2(luma(now),luma(spec.rgb));
    float2 moment=currentY*currentY;
    if(enabled(DENOISE)&&g.w>0&&frame[3].x>0&&all(old>=0)&&all(old<frame[0].xy)){
        // Test the four taps individually before bilinear reconstruction.
        // A rejected foreground tap must not bleed into a distant surface.
        float4 prev=0,reflection=0;
        float wSum=0,wSpec=0;
        float2 square=0;
        float2 fracOld=frac(old-.5);
        int2 start=int2(floor(old-.5));
        float z=direct[p].w;
        [unroll] for(int i=0;i<4;i++){
            int2 q=safe(start+int2(i&1,i>>1));
            float4 h=prevGuide[q];
            if(!validHistory(g,h,z))continue;
            float w=((i&1)!=0?fracOld.x:1-fracOld.x)*((i&2)!=0?fracOld.y:1-fracOld.y);
            prev+=w*prevLight[q];wSum+=w;
            float sw=w*saturate(1-abs(h.w-g.w)*9.);
            reflection+=sw*prevGloss[q];wSpec+=sw;
            square+=float2(w,sw)*prevMoments[q];
        }
        float motion=length(velocity[p]);
        if(wSum>.02){
            prev/=wSum;
            float n=min(prev.a+1.,lerp(48.,24.,saturate(motion*.125)));
            float rate=(missingDiffuse?.6:1.)/n;
            acc=float4(lerp(prev.rgb,now,rate),n);
            moment.x=lerp(square.x/wSum,moment.x,rate);
        }
        if(wSpec>.02){
            reflection/=wSpec;
            float parallax=motion*saturate(spec.w/max(.01,g.z+spec.w))*(1-g.w);
            float n=min(acc.a,lerp(7.,40.,g.w)/(1.+.19*parallax));
            float rate=(missingSpec?.52:1.)/max(1.,n);
            // Short histories follow disocclusions. Only clamp an isolated
            // glossy spike after a stable history has formed.
            float first=luma(reflection.rgb),second=square.y/wSpec;
            float sigma=sqrt(max(0.,second-first*first));
            float bound=first+6.*sigma+.15;
            if(acc.a>6.&&g.w>.15&&currentY.y>bound){
                spec.rgb*=bound/currentY.y;
                moment.y=bound*bound;
            }
            spec.rgb=lerp(reflection.rgb,spec.rgb,rate);
            moment.y=lerp(second,moment.y,rate);
            spec.w=lerp(reflection.w,spec.w,.25);
        }
    }
    moments[p]=min(moment,65000.);
    history[p]=acc;
    glossHistory[p]=spec;
}
[shader("compute")]
[numthreads(8,8,1)]
void denoise(uint3 id:SV_DispatchThreadID){
    int2 p=int2(id.xy);
    if(any(p>=frame[0].xy))return;
    float4 signal=filtered[p],g=guide[p],reflection=filteredGloss[p];
    float3 n=unoct(g.xy),sum=signal.rgb,glossSum=reflection.rgb;
    float total=1.,glossTotal=1.;
    if(enabled(DENOISE)&&g.w>0){
        float2 y0=float2(luma(signal.rgb),luma(reflection.rgb));
        float2 stddev=sqrt(max(0.,squares[p]-y0*y0)/max(1.,signal.w));
        float2 variation=saturate(stddev/(y0+.015));
        float sharp=lerp(.14,.38,saturate(signal.w/40.));
        float2 wide=max(variation,saturate(1.-signal.w/16.));
        sharp*=1.-.50*wide.x;
        [unroll] for(int y=-2;y<=2;y++)[unroll] for(int x=-2;x<=2;x++){
            if(x==0&&y==0)continue;
            int2 q=safe(p+int2(x,y));
            float4 a=guide[q];
            float cosTheta=saturate(dot(n,unoct(a.xy)));
            float w=exp2(-sharp*(x*x+y*y)-abs(a.z-g.z)/(.008+.007*g.z)-18.*(1-cosTheta));
            w*=float(a.w>0);
            float4 b=filteredGloss[q];
            float sw=w*exp2(-abs(a.w-g.w)*13.-(1-cosTheta)*36.-abs(b.w-reflection.w)*.1);
            sw*=smoothstep(.06,.39,g.w);
            sw*=1.+wide.y;
            sum+=filtered[q].rgb*w;total+=w;
            glossSum+=b.rgb*sw;glossTotal+=sw;
        }
        [unroll]for(int k=0;k<8;k++){
            int2 offsets[8]={int2(-3,-2),int2(0,-4),int2(3,-2),int2(-4,0),
                int2(4,0),int2(-3,2),int2(0,4),int2(3,2)};
            int2 q=safe(p+offsets[k]);
            float4 a=guide[q];
            float cosTheta=saturate(dot(n,unoct(a.xy)));
            float w=exp2(-abs(a.z-g.z)/(.012+.009*g.z)-20.*(1-cosTheta));
            float sw=w*exp2(-abs(a.w-g.w)*14.-(1-cosTheta)*44.)*smoothstep(.2,.5,g.w)*wide.y;
            w*=wide.x;
            sum+=filtered[q].rgb*w;total+=w;
            glossSum+=filteredGloss[q].rgb*sw;glossTotal+=sw;
        }
    }
    // Light is filtered before modulation by the original albedo, preserving
    // fine texture detail while reflection bandwidth follows roughness.
    float3 c=direct[p].rgb+albedo[p].rgb*sum/total+glossSum/glossTotal;
    spatial[p]=float4(lightClamp(c),1);
}
float3 ycocg(float3 c){return float3(dot(c,float3(.25,.5,.25)),(c.r-c.b)*.5,c.g*.5-(c.r+c.b)*.25);}
float3 rgb(float3 c){return float3(c.x+c.y-c.z,c.x+c.z,c.x-c.y-c.z);}

// Nine bilinear taps reproduce a separable Catmull-Rom filter. The central
// two cubic coefficients are positive, so they can share one linear lookup.
float3 historyColor(float2 uv){
    float2 pos=floor(uv-.5)+.5;
    float2 t=uv-pos,t2=t*t;
    float2 a=t*(-.5+t*(1.-.5*t));
    float2 b=1.+t2*(-2.5+1.5*t);
    float2 c=t*(.5+t*(2.-1.5*t));
    float2 d=.5*t2*(t-1.);
    float2 loc[3]={pos-1.,pos+c/(b+c),pos+2.};
    float2 w[3]={a,b+c,d};
    float3 sum=0.;
    [unroll] for(int j=0;j<3;j++)[unroll] for(int i=0;i<3;i++){
        float2 sampleUV=float2(loc[i].x,loc[j].y)*frame[0].zw;
        sum+=w[i].x*w[j].y*prevColor.SampleLevel(bilinear,sampleUV,0).rgb;
    }
    return max(0.,sum);
}

[shader("compute")]
[numthreads(8,8,1)]
void temporal(uint3 id:SV_DispatchThreadID){
    int2 p=int2(id.xy);
    if(any(p>=frame[0].xy))return;
    float3 value=current[p].rgb;
    float n=1.;
    if(enabled(TEMPORAL)&&frame[3].x>=1){
        // In a static scene repeated samples of edges belong to the same
        // display pixel, even when jitter alternates the visible primitive.
        bool stationary=frame[6].w>0;
        float2 motion=velocity[p];
        float speed=length(motion);
        // History resolves onto a fixed grid. Only the *geometry* history
        // (above) lives on the jittered grid.
        float2 old=float2(p)+.5+motion;
        if(stationary){
            float4 last=prevColor[p];
            n=min(last.a+1.,64.);
            value=lerp(last.rgb,value,rcp(n));
        }else if(all(old>=.5)&&all(old<frame[0].xy-.5)){
            float3 mu=0,m2=0,lo=1.e5,hi=-1.e5;
            float3 reconstructed=0;
            float total=0;
            [unroll] for(int y=-1;y<=1;y++)[unroll] for(int x=-1;x<=1;x++){
                float3 col=current[safe(p+int2(x,y))].rgb;
                float3 c=ycocg(col);
                mu+=c;m2+=c*c;lo=min(lo,c);hi=max(hi,c);
                float2 r=float2(x,y)+frame[2].xy;
                float w=exp2(-3.5*dot(r,r));
                reconstructed+=col*w;total+=w;
            }
            mu/=9.;
            float3 sigma=sqrt(max(0.,m2/9.-mu*mu));
            float3 estimate=ycocg(historyColor(old));
            bool match=accepted(p,previousPixel(p));
            float radius=match?1.65:1.;
            float3 prior=clamp(estimate,max(lo,mu-radius*sigma),min(hi,mu+radius*sigma));
            float a=1./lerp(13.,5.,saturate(speed*.075));
            if(!match)a=max(a,.42);
            value=lerp(value,reconstructed/total,match?.28:.65);
            float w0=a/(1+luma(value)),w1=(1.-a)/(1+prior.x);
            value=(value*w0+rgb(prior)*w1)/(w0+w1);
        }
    }
    resolved[p]=float4(lightClamp(value),n);
}
