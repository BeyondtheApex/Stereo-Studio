// A single float render target row verifies the values seen by a vertex shader.
// Two rigid records (built-ins or authored), one membrane point, one particle.
#include "../../shaders/poseLayout.slangh"
[[vk::binding(0,0)]] ByteAddressBuffer solved;
[[vk::binding(1,0)]] StructuredBuffer<float4> pad;
[[vk::binding(2,0)]] StructuredBuffer<float4> liquid;
struct Params { uint count,padIndex,flags,bodyCount; };
[[vk::push_constant]] ConstantBuffer<Params> p;
struct Proof {
    float4 pos : SV_Position;
    nointerpolation float4 value : TEXCOORD0;
};
[shader("vertex")]
Proof probeVertex(uint v : SV_VulkanVertexID) {
    uint vertex=v%3, i=v/3;
    Proof outp;
    float x=vertex==0 ? -.9 : vertex==1 ? .9 : 0;
    float y=vertex==2 ? .9 : -.9;
    outp.pos=float4((float(i)*2+1+x)/p.count-1,y,0,1);
    if (i==2) outp.value=(p.flags&1)!=0 ? pad[p.padIndex] : float4(0);
    else if (i==3) outp.value=(p.flags&2)!=0 ? liquid[0] : float4(0);
    else if ((p.flags&4)==0) outp.value=float4(0);
    else {
        uint base=p.bodyCount==0 ? STUDIO_POSE_STRIDE*i : STUDIO_POSE_EXTRA+STUDIO_POSE_STRIDE*i*(p.bodyCount-1);
        outp.value=float4(asfloat(solved.Load3(base+STUDIO_POSE_XYZ)),asfloat(solved.Load(base+12)));
    }
    return outp;
}
[shader("fragment")]
float4 probeFragment(Proof input) : SV_Target { return input.value; }
