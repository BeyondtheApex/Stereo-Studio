#include "style/Inputs.slangh"

float3 paperSurface(SurfacePoint point, uniform ObjectTags tags,
        uniform float3 sky, uniform float3 haze, uniform float3 moon, uniform float3 ink, uniform float3 stars, uniform float strength) {
    float3 color=point.color;
    if(tags.kind!=3u){
        float light=saturate(dot(point.normal,point.view));
        return color+.012*sky*(1.-light);
    }
    float3 v=point.localPosition;
    if(point.albedo.b>1.){
        float2 q=point.position.xy;
        float tide=point.time*.57;
        float x=q.x;
        float above=q.y-1.045;
        float h=abs(above);
        float swell=sin(8.*x+14.*h+tide*1.7)+.53*cos(14.*x-5.*h+tide);
        float flow=sin(116.*h+1.09*swell+tide*2.)*.58+.42*sin(232.*h-2.34*swell+1.3*tide);
        if(above<0.)x+=.024*flow;
        float2 r=float2(x+1.31,h-.539);
        float d=length(r);
        float3 s=lerp(haze,sky,smoothstep(0.,.77,h));
        s*=1.-.64*smoothstep(.62,1.73,h);
        s+=.182*moon*exp(-4.3*d*d);
        float2 cell=floor(float2(x,h)*27.);
        float seed=frac(sin(dot(cell,float2(13.41,21.725)))*8231.42);
        float2 spark=frac(float2(x,h)*27.)-.5;
        s+=stars*step(.982,seed)*(1.-smoothstep(.018,.12,length(spark)))*
            smoothstep(.51,.9,h)*(.51+.18*sin(tide*3.+cell.x));
        float3 litMoon=moon*(.75+.17*r.y);
        s=lerp(s,litMoon,1.-smoothstep(.215,.22,d));
        float ridge=.167+.091*sin(2.75*x+.07)+.053*sin(x*4.13)+.021*sin(x*12.21);
        float hill=.094+.054*cos(x*2.19-2.1)+.009*sin(x*15.);
        s=lerp(s,lerp(ink,sky,.38),1.-smoothstep(ridge-.006,ridge+.003,h));
        s=lerp(s,ink,1.-smoothstep(hill-.005,hill+.003,h));
        if(above<0.){
            float fleck=smoothstep(.7,.94,flow+.046*swell);
            float lane=exp(-6.84*abs(r.x-.125*swell));
            s=lerp(s,sky,.45)*(.31+.143*flow)+ink*.68;
            s+=moon*fleck*(.026+.645*lane)*smoothstep(.053,.131,h);
        }
        return s;
    }
    if(point.albedo.r<2.){
        float stripe=.86+.11*cos(177.*v.y);
        return color*stripe;
    }
    // Printed wave crests lie in the local frame of the paper globe.
    float a=atan2(v.x,v.z);
    float y=(v.y-.142)/.121;
    float fold=.92+.053*cos(y*90.);
    float front=saturate(dot(point.normal,point.view));
    float2 uv=float2(a*3.81972,y*6.);
    float wave=5.;
    for(int j=0;j<2;j++){
        float2 k=float2(uv.x+.5*j,uv.y+.5*j);
        float2 delta=float2(frac(k.x+.5)-.5,frac(k.y)-.5);
        float r=length(delta);
        float arc=abs(frac((r-.05)*7.)-.5)*.142857;
        if(delta.y>-.02&&r<.52)wave=min(wave,arc);
    }
    float aa=max(.01,length(fwidth(uv))*.33);
    float pigment=(1.-smoothstep(.011,.013+aa,wave))*(1.-smoothstep(.07,.28,aa));
    float mask=1.-smoothstep(.18,.25,abs(y+.26));
    float3 tint=lerp(float3(.88,.46,.33),float3(1.,1.,.77),front);
    tint=lerp(tint,float3(.13,.14,.17),pigment*mask*.82);
    return color*strength*fold*tint*(.76+.09*y);
}

float3 paperFinish(FinishPoint point,
        uniform float3 ink) {
    float3 c=point.color;
    float shade=1.-smoothstep(.025,.28,luminance(c));
    return c*lerp(float3(1.,.98,.963),float3(.79,.961,1.099),shade)+shade*ink*.13;
}
