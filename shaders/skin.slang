#include "core.slang"
struct RestVertex {
    float4 position;
    float4 normal;
    float4 tangent;
    float4 uv;
    uint4 joint;
    float4 weight;
};
[[vk::binding(2,0)]] StructuredBuffer<RestVertex> rest;
[[vk::binding(3,0)]] StructuredBuffer<float4x4> jointWorld;
[[vk::binding(4,0)]] RWStructuredBuffer<SurfaceVertex> skinned;

struct ShapeDelta { float4 position;float4 normal; };
[[vk::binding(15,0)]] StructuredBuffer<uint2> shapeRows;
[[vk::binding(16,0)]] StructuredBuffer<ShapeDelta> shapeDeltas;
[[vk::binding(17,0)]] StructuredBuffer<float> shapeWeights;
struct ExtraSkin { uint4 joint;float4 weight; };
[[vk::binding(18,0)]] StructuredBuffer<ExtraSkin> correctedSkin;
struct SkinGroup { uint4 vertices; uint4 offsets; };
[[vk::binding(19,0)]] StructuredBuffer<SkinGroup> batches;
float4x4 skinTransform(uint4 j,float4 w) {
    float4x4 m=jointWorld[j.x]*w.x;
    if(w.y>0)m+=jointWorld[j.y]*w.y;
    if(w.z>0)m+=jointWorld[j.z]*w.z;
    if(w.w>0)m+=jointWorld[j.w]*w.w;
    return m;
}
#ifdef STUDIO_PRESSURE
#include "pressure.slang"
#endif
[shader("compute")]
[numthreads(128,1,1)]
void skin(uint3 gid: SV_DispatchThreadID) {
    uint i=gid.x,destination=i,actor=0;
    uint4 bases=0;
    if((world.count.w&2)!=0){
        SkinGroup job=batches[i>>7];
        uint lane=i&127;
        if(lane>=job.vertices.z)return;
        i=job.vertices.x+lane;
        destination=job.vertices.y+lane;
        actor=job.vertices.w;
        bases=job.offsets;
    }else if(i>=world.flags.x)return;
    RestVertex a=rest[i];
    if(world.count.z!=0){
        uint2 row=shapeRows[i];
        for(uint j=0;j<row.y;j++){
            ShapeDelta d=shapeDeltas[bases.z+row.x+j];
            float value=shapeWeights[bases.y+uint(d.position.w)];
            a.position.xyz+=value*d.position.xyz;
            a.normal.xyz+=value*d.normal.xyz;
            a.uv.z+=value*d.normal.w;
        }
    }
    float4x4 m=skinTransform(bases.x+a.joint,a.weight);
    if((world.count.w&1)!=0 && a.uv.w!=0){
        // Blend pairs follow all shape weights.
        uint pair=world.count.z+2*actor;
        float blend=shapeWeights[pair+(a.uv.w<0 ? 1 : 0)];
        if(blend>0){
            ExtraSkin other=correctedSkin[bases.w+uint(abs(a.uv.w))-1];
            m=m*(1-blend)+skinTransform(bases.x+other.joint,other.weight)*blend;
        }
    }
    SurfaceVertex v;
    v.position=float4(mul(m,float4(a.position.xyz,1)).xyz,0);
    float3 n=normalize(mul(m,float4(a.normal.xyz,0)).xyz);
    float3 t=mul(m,float4(a.tangent.xyz,0)).xyz;
    t-=n*dot(t,n);
    if(dot(t,t)<1e-12)t=cross(n,abs(n.y)>.98 ? float3(1,0,0):float3(0,1,0));
    v.normal=float4(n,0);
    v.tangent=float4(normalize(t),a.tangent.w);
    // The override slot is consumed above. Carry signed hand coverage in
    // its place, leaving the material kind in normal.w untouched.
    v.uv=float4(a.uv.xyz,a.normal.w);
#ifdef STUDIO_PRESSURE
    applyPressure(v,actor,a.position.w);
#endif
    skinned[destination]=v;
}
