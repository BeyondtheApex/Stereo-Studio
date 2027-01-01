#include "Common.slangh"
// Depth-tested droplets in two camera-relative, wind-advected boxes. Stereo
// uses the same population. The shutter is shortened during fast flight.
struct Streak {
    float4 position:SV_Position;
    noperspective float2 uv:TEXCOORD0;
    nointerpolation float strength:TEXCOORD1;
};
uint scramble(uint v){
    v^=v>>16;v*=0x7feb352du;v^=v>>15;v*=0x846ca68bu;return v^(v>>16);
}
float unormRand(uint v){return float(scramble(v)>>8)*(1./16777216.);}
[shader("vertex")]
Streak droplet(uint corner:SV_VulkanVertexID,uint instance:SV_VulkanInstanceID,uint eye:SV_ViewID){
    Streak o;
    o.position=float4(0.,0.,2.,1.);o.uv=0.;o.strength=0.;
    float intensity=precipitation();
    if(intensity<.005)return o;
    uint key=scramble(instance+uint(frame[3].w));
    float weight=unormRand(key+12);
    float abundance=saturate((intensity-weight)*13.+.5)*ramp(.005,.06,intensity);
    if(abundance==0.)return o;
    bool near=instance<3900;
    float side=near?9.:32.;
    float seed=unormRand(key+27);
    float3 origin=float3(unormRand(key),unormRand(key+2),unormRand(key+9));
    float t=timeNow();
    float3 wind=float3(-3.3+1.4*unormRand(key+8),-5.1-5.2*seed,.68+unormRand(key+4));
    float3 offset=wind*t;
    // Integrate the gust analytically. The streak follows the derivative of
    // the same trajectory, even late in the shot.
    float gust=.64*t+1.7,turbulence=1.3*t+seed*9.;
    offset.x+=.53*cos(turbulence)-(.84/.64)*cos(gust);
    wind.x+=.84*sin(gust)-.689*sin(turbulence);
    float3 point=(frac((offset-frame[8].xyz)/side+origin)-.5)*side;
    float3 v=cameraSpace(point-frame[9].xyz*eyeOffset(eye),9);
    if(v.z<.33)return o;
    float3 speed=wind-frame[30].xyz;
    float shutter=.011/(1.+length(speed)*.018);
    float3 travel=cameraSpace(speed,9)*shutter;
    float3 first=v-.5*travel,last=v+.5*travel;
    float2 a=first.xy/(frame[1].xy*max(.12,first.z)),b=last.xy/(frame[1].xy*max(.12,last.z));
    float2 axis=.5*(b-a)*frame[0].xy;
    float len=max(.001,length(axis));
    float2 normal=float2(axis.y,-axis.x)/len;
    float2 middle=.5*(a+b);
    float2 delta=(b-a)*min(1.,frame[0].y*(.032+.039*seed)/len);
    a=middle-.5*delta;b=middle+.5*delta;
    // Combine the pixel filter, projected radius and near-field defocus.
    float blur=sqrt(1.28+sq((.0023+.0015*seed)*frame[0].y/v.z));
    blur=min(blur,9.);
    float2 dir=float2(corner==0||corner==3||corner==5?-1.:1.,corner==0||corner==1||corner==3?-1.:1.);
    float2 p=lerp(a,b,.5+.5*dir.y)+normal*dir.x*blur*2.*frame[0].zw;
    float edge=ramp(.5,.39,max3(abs(point/side)))*ramp(.45,1.26,v.z);
    float size=lerp(.13,1.,seed*seed);
    float spec=.6+.4*sin(1.7*point.y+.8*point.x+seed*23.);
    float light=.078+.148*spec+.238*flash();
    // Distant trails merge into a low-contrast veil. Rare large drops
    // collect highlights around the deck lights.
    float attenuation=min(1.,4.6/(.62+v.z))*(near?1.:.85);
    float sparkle=1.+ramp(3.,.16,abs(frame[8].y+point.y-2.))*spec;
    o.position=float4(p*v.z,frame[1].z,v.z);
    o.uv=dir;
    float coverage=min(1.,.00145*frame[0].y/(v.z*blur));
    o.strength=abundance*edge*light*size*attenuation*coverage*min(1.,32./len)*sparkle;
    return o;
}
[shader("fragment")]
float4 precipitate(Streak s):SV_Target0 {
    float v=exp(-3.8*sq(s.uv.x))*ramp(1.,.39,abs(s.uv.y))*(.92+.28*s.uv.y);
    return float4(s.strength*v*float3(.62,.8,1.),1.);
}
