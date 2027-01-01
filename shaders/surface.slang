#define STUDIO_SURFACE 1
#include "core.slang"
#include "poseLayout.slangh"
#include "style/material.slang"
[[vk::binding(20,0)]] Texture2D<float4> baseMap;
[[vk::binding(21,0)]] Texture2D<float4> normalMap;
[[vk::binding(22,0)]] Texture2D<float4> metalMap;
[[vk::binding(23,0)]] SamplerState materialSampler;
struct Vertex {
    [[vk::location(0)]] float4 p : POSITION;
    [[vk::location(1)]] float4 n : NORMAL;
    [[vk::location(2)]] float4 t : TANGENT;
    [[vk::location(3)]] float4 uv : TEXCOORD0;
};
struct Surface {
    float4 clip : SV_Position;
    float3 p : TEXCOORD0;
    float4 n : TEXCOORD1;
    float4 t : TEXCOORD2;
    float4 uv : TEXCOORD3;
    nointerpolation uint eye : TEXCOORD4;
    float3 localP : TEXCOORD5;
};
float3 qrot(float4 q,float3 p){return p+2.0*cross(q.xyz,cross(q.xyz,p)+q.w*p);}
float3 worldPosition(Vertex v,out float3 n){
    n=v.n.xyz;
    float3 p=v.p.xyz;
    if(draw.flags.x!=0 || v.p.w<.5)return p;
    bool prop=v.p.w<1.5;
    uint object=uint(v.p.w+.5);
    if(object>=3){
        uint slot=object-3;
        if(slot>=world.count.y||solved.Load(STUDIO_POSE_STATUS)!=0)return float3(0,-100,0);
        uint addr=STUDIO_POSE_EXTRA+slot*STUDIO_POSE_STRIDE;
        float4 rot=asfloat(solved.Load4(addr));
        n=qrot(rot,n);
        return qrot(rot,p)+asfloat(solved.Load3(addr+STUDIO_POSE_XYZ));
    }
    if(!prop&&world.paint.w<.5)return float3(0,-100,0);
    if(world.flags.y>0&&solved.Load(STUDIO_POSE_STATUS)==0){
        uint addr=prop?STUDIO_POSE_STRIDE:0;
        float4 rot=asfloat(solved.Load4(addr));
        n=qrot(rot,n);
        return qrot(rot,p)+asfloat(solved.Load3(addr+STUDIO_POSE_XYZ));
    }
    return p+(prop?world.prop.xyz:world.hand.xyz);
}
[shader("vertex")]
float4 shadowVertex(Vertex v) : SV_Position {
    float3 n;return mul(world.lightVP,float4(worldPosition(v,n),1));
}
[shader("fragment")]
void shadowDepth() {}
[shader("vertex")]
Surface surfaceVertex(Vertex v,uint eye:SV_ViewID){
    Surface o;
    float3 n;
    o.p=worldPosition(v,n);
    o.n=float4(n,v.n.w);o.t=v.t;o.uv=v.uv;o.eye=eye;o.localP=v.p.xyz;
    if(draw.flags.x==0&&v.p.w==1)o.uv.xyz=world.paint.xyz;
    o.clip=mul(world.eyeVP[eye],float4(o.p,1));
    return o;
}
struct MaterialUV {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
};
// Reuse the native pose and projection. Compute the two normalized axes
// before interpolation so the unlit path has just one float2 varying.
[shader("vertex")]
MaterialUV emissionVertex(Vertex v,uint eye:SV_ViewID){
    float3 n;
    float3 p=worldPosition(v,n);
    MaterialUV o;
    o.clip=mul(world.eyeVP[eye],float4(p,1));
    float4 local=float4(v.p.xyz,1.);
    o.uv=float2(dot(draw.base,local),dot(draw.surface,local));
    return o;
}
float shadows(float3 p,float3 n,float3 l){
    if(world.control.w<.5)return 1;
    float4 q=mul(world.lightVP,float4(p+n*.0015,1));
    float3 t=q.xyz/q.w;t.xy=t.xy*.5+.5;
    if(any(t<0)||any(t>1))return 1;
    float visibility=0;
    float bias=.00011+.00042*(1-saturate(dot(n,l)));
    float radius=world.control.z;
    [unroll]for(int y=-1;y<=1;y++)[unroll]for(int x=-1;x<=1;x++){
        float2 uv=t.xy+float2(x,y)*radius;
        visibility+=sunMap.SampleCmpLevelZero(shadowSample,uv,t.z-bias);
    }
    return visibility/9;
}
[[vk::binding(12,0)]] StructuredBuffer<float4> pad;
[[vk::binding(14,0)]] StructuredBuffer<float> heights;
float3 padPoint(int2 ij){
    int2 limit=int2(world.simulation.yz);
    ij=clamp(ij,int2(0),limit-1);
    return pad[ij.x+limit.x*ij.y].xyz;
}
float fluidHeight(int2 ij){
    ij=clamp(ij,int2(0),int2(40));
    return heights[ij.x+41*ij.y];
}
float3 fluidPoint(int2 ij){
    float2 xz=(float2(ij)-20)*(.075/20)+world.apparatus.xy;
    float h=fluidHeight(ij)*4+fluidHeight(ij+int2(1,0))+fluidHeight(ij-int2(1,0))+
        fluidHeight(ij+int2(0,1))+fluidHeight(ij-int2(0,1));
    return float3(xz.x,h*.125,xz.y);
}
[shader("vertex")]
Surface surfaceGrid(uint id:SV_VulkanVertexID, uint eye:SV_ViewID){
    bool water=draw.flags.x==3;
    uint nx=water?40:uint(world.simulation.y-1);
    uint n=id/6,corner=id%6;
    int2 ij=int2(n%nx,n/nx);
    ij+=int2((corner==2||corner==3||corner==5)?1:0,(corner==1||corner==2||corner==3)?1:0);
    int2 u=int2(1,0),v=int2(0,1);
    float3 p=water?fluidPoint(ij):padPoint(ij);
    float3 a=water?fluidPoint(ij+u)-fluidPoint(ij-u):padPoint(ij+u)-padPoint(ij-u);
    float3 b=water?fluidPoint(ij+v)-fluidPoint(ij-v):padPoint(ij+v)-padPoint(ij-v);
    Surface o;
    o.n=float4(normalize(cross(b,a)),water?13:12);
    o.p=p;o.t=float4(a,1);
    o.uv=water?float4(.016,.136,.165,.12):float4(.17,.302,.314,.72);
    o.localP=float3(ij,0);o.eye=eye;o.clip=mul(world.eyeVP[eye],float4(p,1));return o;
}
#include "standard/BRDF.slangh"
#include "style/StageLighting.slangh"
#include "style/StageMaterial.slangh"
[shader("fragment")]
float4 surfacePixel(Surface i):SV_Target { return shadeStage(i); }
