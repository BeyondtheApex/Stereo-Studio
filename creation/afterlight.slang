#include "style/Inputs.slangh"

float inkNoise(float2 xy){
    float2 i=floor(xy),f=frac(xy);
    f=f*f*(3-2*f);
    return lerp(lerp(hash21(i),hash21(i+float2(1,0)),f.x),
                lerp(hash21(i+float2(0,1)),hash21(i+1),f.x),f.y);
}
float cloud(float2 p){
    return inkNoise(p)*.54+inkNoise(p*2.16+17)*.30+inkNoise(p*4.45-32.0)*.16;
}

float3 posterSurface(SurfacePoint point, uniform ObjectTags tags,
        uniform float3 horizon, uniform float3 zenith, uniform float3 blue, uniform float2 tiles, uniform Slot3 amber, uniform float sweep) {
    float3 p=point.position;
    float3 c=point.color;
    float3 n=point.normal;
    if(tags.kind==3 && p.z < -12) {
        float h=smoothstep(.0,6.6,p.y);
        float3 sky=lerp(horizon,zenith,h);
        float2 xy=p.xy*float2(.34,1.18)+float2(-.045*point.time,.0);
        float f=cloud(xy+float2(12,2.6));
        float g=cloud(xy*float2(.42,2.3)-.45);
        float w=smoothstep(.49,.54,f+.095*g)*smoothstep(1.,2.35,p.y);
        float lining=smoothstep(.31,.68,g)*smoothstep(.51,.47,f);
        float3 ink=lerp(amber.value*1.38,float3(.425,.237,.365),smoothstep(.45,.79,f));
        float haze=exp(-length((p.xy-float2(-1.8,2.34))*float2(.52,.81)));
        return lerp(sky,ink,w*.54)+amber.value*(.85*haze+.22*lining);
    }
    if(tags.kind==3) {
        float line=1-smoothstep(.11,.26,abs(p.y-1.085));
        return p.z<-4 ? c*float3(1.,.91,.92)+blue*.38+amber.value*line*.074 : c;
    }
    if(!tags.actor && tags.kind==5 && n.y>.85 && p.y<.01){
        float2 cell=p.xz/tiles;
        float2 a=max(fwidth(cell),.0002);
        float2 dist=abs(frac(cell)-.5);
        float2 seam=1-smoothstep(.005-.5*a,.005+.5*a,dist);
        seam*=saturate(.012/a);
        c*=1-.57*max(seam.x,seam.y);
        c*=.98+.07*hash21(floor(cell+.5));
    }
    float value=max(.001,luminance(c));
    float band=pow(value,.55)*5.5;
    float stage=floor(band)+smoothstep(.31,.62,frac(band));
    float3 graphic=c*(pow(max(.3,stage)/5.5,1.818)/value);
    float grazing=pow(saturate(1-dot(n,point.view)),3.5);
    float rim=saturate(dot(n,normalize(float3(.34,.6,-.76))));
    float flash=p.x+.23*p.y-sweep;
    float3 streak=amber.value*(.15*exp(-flash*flash*3.6));
    float3 lit=lerp(c,graphic,tags.actor?.33:.58)+streak*point.albedo;
    return lit+amber.value*grazing*rim*.29;
}

float3 posterFinish(FinishPoint point, uniform DepthImage depth,
        uniform float3 blue, uniform float paper, uniform float edge, uniform float grain) {
    float3 c=lerp(point.color,float3(1,.882,.677)*point.color+blue*(1-point.color),paper);
    float z=depth.load(int2(point.uv*point.size));
    float mark=depth.outline(int2(point.uv*point.size),z);
    float fiber=hash21(floor(point.uv*point.size));
    float coarse=inkNoise(point.uv*float2(210,119));
    c=lerp(c,blue*.66,mark*edge*smoothstep(.1,.7,z));
    c+=grain*((fiber-.5)+.5*(coarse-.5));
    return lerp(point.color,c,point.strength);
}
