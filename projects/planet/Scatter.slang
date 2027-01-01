#include "Medium.slangh"
#include "Burst.slangh"
[[vk::binding(4)]] [[vk::image_format("rg16f")]] RWTexture3D<float2> radiance;
[[vk::binding(5)]] Texture3D<float2> previousLight;
[[vk::binding(6)]] SamplerState linearClamp;

float pathDistance(float3 q,float3 a,float3 b){
    float3 dir=b-a;
    float3 v=q-a-dir*saturate(dot(q-a,dir)/dot(dir,dir));
    return dot(v,v);
}

// Deposit energy around a leader and lateral branches inside the cloud.
// The first stroke starts near the centre. Subsequent return strokes
// light the branches with a short delay and a wider extent.
[shader("compute")]
[numthreads(4,4,4)]
void energize(uint3 id:SV_DispatchThreadID){
    if(burst()<.002||disabled(2))return;
    uint w,h,z;radiance.GetDimensions(w,h,z);
    float3 uv=(float3(id)+.5)/float3(w,h,z);
    float3 p=burstPosition(uv);
    Medium m=density(p,heightOf(p),.12,true);
    float water=max(0.,m.extinction-.8*m.rain);
    float3 q=(uv-.5)*float3(4.8,3.6,2.5);
    // Bend the leader through the same air mass as the surrounding cells.
    // Each strike samples a different slice, fixed for the whole burst.
    float3 flow=advect(p,heightOf(p));
    float3 bend=volume(flow*.016+float3(.72,.19,.38),1.6).arg-.5;
    q+=bend*float3(.18,.41,.29);
    float3 a=float3(-.78,.22,-.09),b=float3(-.28,.05,.06);
    float3 c=float3(.24,-.09,-.04),d=float3(.85,.14,.16);
    float trunk=min(pathDistance(q,b,c),min(pathDistance(q,a,b),pathDistance(q,c,d)));
    float fork=min(pathDistance(q,c,float3(.57,-.58,.12)),
                   pathDistance(q,b,float3(-.12,.61,-.14)));
    float age=frame[31].z;
    float reach=lerp(.35,1.12,ramp(.0,.18,age));
    float sweep=ramp(reach+.32,reach-.18,length(q.xy));
    float core=exp(-trunk*29.)+.46*exp(-fork*53.)*ramp(.008,.12,age);
    float excitation=(2.9*core*sweep+.33*exp(-trunk*5.8))*(.29+.71*(1.-exp(-water*3.)));
    radiance[id]=float2(excitation,water);
}

// Approximate successive orders of multiple scattering on a 3-D grid.
// Use increasing radii with the central value retained at every pass.
// Cloud water scatters light back into the field. Gaps let light escape.
struct Bounce {float stride;};
[[vk::push_constant]] ConstantBuffer<Bounce> bounce;
[shader("compute")]
[numthreads(4,4,4)]
void scatterLight(uint3 id:SV_DispatchThreadID){
    if(burst()<.002||disabled(2))return;
    uint w,h,z;radiance.GetDimensions(w,h,z);
    float3 uv=(float3(id)+.5)/float3(w,h,z);
    float2 centre=previousLight[id];
    float3 delta=bounce.stride/float3(w,h,z);
    float sum=0.;
    [unroll]for(int i=0;i<8;i++){
        float3 signDir=float3((i&1)!=0?1.:-1.,(i&2)!=0?1.:-1.,(i&4)!=0?1.:-1.);
        float3 offset=signDir*delta;
        float2 neighbour=previousLight.SampleLevel(linearClamp,uv+offset,0.);
        float path=length(offset*burstSpan());
        float tau=.5*(centre.y+neighbour.y)*path;
        sum+=neighbour.x*exp(-.048*tau);
    }
    float inertia=lerp(.38,.67,saturate(centre.y*.73));
    radiance[id]=float2(centre.x*inertia+.122*sum,centre.y);
}
