#include "Scene.slangh"
[[vk::binding(8)]] RWStructuredBuffer<uint> commands;
struct Bounds {uint count;};
[[vk::push_constant]] ConstantBuffer<Bounds> limits;
bool inFront(float3 p,float3 e,float3 axis){return dot(p,axis)+dot(e,abs(axis))>=-.01;}
bool visible(Obj o,Camera c){
    float3 p=o.center.xyz-c.pos,e=o.extent.xyz;
    float4 l=frame[1];
    // Expand by the largest possible sample offset at both viewport edges.
    float3 h=c.front*l.z*(1+frame[0].z),v=c.front*l.w*(1+frame[0].w);
    return dot(p,c.front)+dot(e,abs(c.front))>l.x&&dot(p,c.front)-dot(e,abs(c.front))<l.y&&
        inFront(p,e,h+c.right)&&inFront(p,e,h-c.right)&&inFront(p,e,v+c.up)&&inFront(p,e,v-c.up);
}
[shader("compute")]
[numthreads(64,1,1)]
void classify(uint3 id:SV_DispatchThreadID){
    uint i=id.x;
    if(i>=limits.count)return;
    Obj o=objects[i];
    bool keep=!enabled(CULL);
    for(uint v=0;v<uint(frame[3].y)&&!keep;v++)keep=visible(o,camera(v));
    if((o.extent.w==3&&!enabled(GLASS))||(o.extent.w==2&&!enabled(DECALS)))keep=false;
    commands[5*i]=keep?o.mesh.z:0;
    commands[5*i+1]=keep?1:0;
    commands[5*i+2]=o.mesh.y;
    commands[5*i+3]=o.mesh.x;
    commands[5*i+4]=i;
}
struct Pixel {
    float4 clipPos:SV_Position;
    float3 n:NORMAL;
    float4 t:TANGENT;
    float2 uv:TEXCOORD0;
    // One flat varying serves both the opaque and glass fragments.
    nointerpolation uint token:TEXCOORD1;
    float3 world:TEXCOORD2;
};
[shader("vertex")]
Pixel project(uint id:SV_VulkanVertexID,uint instance:SV_VulkanInstanceID,uint eye:SV_ViewID){
    Obj o=objects[instance];Vertex v=vertices[id];Pixel f;
    f.world=transform(o,v.p.xyz);
    f.clipPos=clip(localPoint(camera(eye),f.world));
    f.n=normalOf(o,v.n.xyz);f.t=float4(tangentOf(o,v.t.xyz),v.t.w*o.center.w);
    f.uv=uvOf(v);f.token=o.mesh.w|(instance<<16);
    return f;
}
float4 map(float slot,float2 uv,float2 dx,float2 dy){
    if(slot<0)return 1;
    return textures[NonUniformResourceIndex(uint(slot))].SampleGrad(maps,uv,dx,dy);
}
struct GBuffer {
    float4 base:SV_Target0;
    float4 normal:SV_Target1;
    float4 f0:SV_Target2;
    float4 radiance:SV_Target3;
};
GBuffer shade(Pixel f,bool front,out float4 original){
    Material m=materials[f.token&65535u];
    float2 dx=ddx(f.uv),dy=ddy(f.uv);
    float4 base=m.base*map(m.tex.x,f.uv,dx,dy);
    float3 ng=unit(cross(ddx(f.world),ddy(f.world)));
    if(dot(ng,f.n)<0)ng=-ng;
    float4 spec=map(m.tex.y,f.uv,dx,dy);
    float3 d=map(m.tex.z,f.uv,dx,dy).rgb;
    float3 e=map(m.tex.w,f.uv,dx,dy).rgb;
    Surface s=decode(m,base,spec,d,e,unit(f.n),f.t);
    // Keep face normals for robust ray offsets. Account for unresolved
    // normal variance in the specular lobe before the masked discard.
    float3 nx=ddx(s.n),ny=ddy(s.n);
    float variance=min(.035,.055*(dot(nx,nx)+dot(ny,ny)));
    s.rough=min(1.,sqrt(sqrt(s.rough*s.rough*s.rough*s.rough+variance)));
    if(cutout(m,base.a))discard;
    if(!front){s.n=-s.n;ng=-ng;}
    float2 face=oct(ng);
    original=float4(base.rgb,s.metal);
    GBuffer g;
    g.base=float4(s.albedo,s.metal);g.normal=float4(oct(s.n),s.rough,face.x);
    g.f0=float4(s.f0,face.y);
    g.radiance=float4(s.emission,1);
    return g;
}
[shader("fragment")]
GBuffer geometry(Pixel f,bool front:SV_IsFrontFace){
    float4 unused;
    return shade(f,front,unused);
}
struct Detailed {GBuffer shaded;float4 original:SV_Target4;};
[shader("fragment")]
Detailed detailed(Pixel f,bool front:SV_IsFrontFace){
    Detailed d;
    d.shaded=shade(f,front,d.original);
    return d;
}
[shader("fragment")]
float4 decal(Pixel f):SV_Target0{
    Material m=materials[f.token&65535u];
    float4 base=m.base*map(m.tex.x,f.uv,ddx(f.uv),ddy(f.uv));
    return base;
}
// Store the nearest transparent interface independently. The opaque buffer
// remains available for depth-tested refraction, motion and disocclusion.
struct Interface {float4 normal:SV_Target0;float4 tint:SV_Target1;};
[shader("fragment")]
Interface glass(Pixel f,bool front:SV_IsFrontFace){
    Material m=materials[f.token&65535u];
    float2 dx=ddx(f.uv),dy=ddy(f.uv);
    float4 base=m.base*map(m.tex.x,f.uv,dx,dy);
    Surface s=decode(m,base,map(m.tex.y,f.uv,dx,dy),map(m.tex.z,f.uv,dx,dy).rgb,0,unit(f.n),f.t);
    Interface layer;
    // Store an exact, non-denormal half-float token for matching the
    // secondary ray against the very same glass instance in the TLAS.
    layer.normal=float4(oct(front?s.n:-s.n),s.rough,f16tof32((f.token>>16)+1024u));
    layer.tint=float4(base.rgb,m.workflow.z);
    return layer;
}
