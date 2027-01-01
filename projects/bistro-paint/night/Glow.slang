// A narrow optical spread complements the broad lamp diffusion. Both
// inputs come exclusively from visible emissive surfaces, never albedo.
[[vk::binding(0)]] Texture2D<float4> mask;
[[vk::binding(1)]] Texture2D<float4> halo;
[[vk::binding(2)]] SamplerState linearClamp;
[[vk::binding(3)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> output;
[[vk::binding(4)]] StructuredBuffer<float4> frame;
[[vk::binding(5)]] Texture2D<float> depth;
[[vk::binding(6)]] StructuredBuffer<float4> lights;
#include "Visibility.slangh"
struct Eye { uint eye; uint lightCount; };
[[vk::push_constant]] ConstantBuffer<Eye> params;

// Integrate 1/(radius^2 + distance^2) along the part of a camera ray
// within each source volume. The opaque depth stops the integral, while
// the precomputed visibility estimates shadowing between lamp and air.
float3 scattering(float2 uv) {
    uint cam=6+8*params.eye;
    float2 plane=(2*uv-1)*frame[1].zw;
    float3 v=frame[cam+3].xyz+plane.x*frame[cam+1].xyz-plane.y*frame[cam+2].xyz;
    float nearZ=frame[1].x, farZ=frame[1].y;
    // Integrate four depth samples separately at a silhouette. Filtering
    // depth before intersection would place a blocker in empty space.
    int2 p=int2(uv*frame[0].xy);
    int2 last=int2(frame[0].xy)-1;
    float4 z=float4(depth[clamp(p+int2(-1,-1),0,last)],depth[clamp(p+int2(1,-1),0,last)],
                    depth[clamp(p+int2(-1,1),0,last)],depth[clamp(p+int2(1,1),0,last)]);
    float4 stop=length(v)*nearZ*farZ/(farZ-z*(farZ-nearZ));
    float end=max(max(stop.x,stop.y),max(stop.z,stop.w));
    v=normalize(v);
    float3 sum=0;
    [loop] for(uint i=0;i<params.lightCount;i++) {
        float4 lamp=lights[2*i];
        float3 center=lamp.xyz-frame[cam].xyz;
        float along=dot(v,center);
        float range=min(2.25,.36*lamp.w);
        if(along+range<=0 || along-range>=end)continue;
        float3 offset=along*v-center;
        float r2=dot(offset,offset);
        float remaining=range*range-r2;
        if(remaining<=0)continue;
        float span=sqrt(remaining);
        float lo=max(-span,-along);
        float hi=min(span,end-along);
        if(hi<=lo)continue;
        float4 source=lights[2*i+1];
        float inner=.067+.012*sqrt(source.w);
        float inv=rsqrt(r2+inner*inner);
        float4 segment=clamp(stop-along,lo,hi);
        float path=(dot(atan(segment*inv),.25)-atan(lo*inv))*inv;
        float3 samplePos=offset+clamp(-.34*span,lo,hi)*v;
        float vis=lampVisibility(i,samplePos,length(samplePos),lamp.w,1.);
        float taper=remaining/(range*range);
        sum+=source.rgb*(source.w*path*vis*taper*taper);
    }
    return sum*float3(.000285,.000223,.00015);
}

[shader("compute")]
[numthreads(8,8,1)]
void nightGlow(uint3 tid:SV_DispatchThreadID) {
    uint w,h;
    mask.GetDimensions(w,h);
    if(tid.x>=w || tid.y>=h) return;
    float2 uv=(tid.xy+.5)/float2(w,h);
    float2 stepUV=(h/270.)/float2(w,h);
    float3 nearGlow=0;
    float norm=0;
    [unroll]for(int j=-2;j<=2;j++) [unroll]for(int i=-2;i<=2;i++){
        float2 d=float2(i,j)*1.58;
        float weight=exp(-.5*dot(d,d)/3.5);
        nearGlow+=weight*mask.SampleLevel(linearClamp,uv+d*stepUV,0).rgb;
        norm+=weight;
    }
    float3 broad=halo[tid.xy].rgb*float3(3.15,2.12,1.18);
    float3 core=nearGlow/norm*float3(1.13,.98,.73);
    output[tid.xy]=float4(1-exp(-broad-core-scattering(uv)),1);
}
