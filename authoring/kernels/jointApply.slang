#include "publication.slangh"
#include "geometry.slangh"

struct StudioParams {
    uint count;
    STUDIO_PUBLICATION_ARGS(0)
    STUDIO_PUBLICATION_ARGS(1)
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_PUBLICATION(0, packets)
STUDIO_PUBLICATION(1, base)
[[vk::binding(2, 0)]] StructuredBuffer<uint> rows;
[[vk::binding(3, 0)]] StructuredBuffer<uint2> route;
struct StudioRecord4 {
    float4 pivot;
    float4 origin;
    float4 inverse;
};
[[vk::binding(4, 0)]] StructuredBuffer<StudioRecord4> table;
STUDIO_MATRIX_RECORD(5)
[[vk::binding(5, 0)]] RWStructuredBuffer<StudioRecord5> result;

// Signed 1-based axes are compile-time integers. A reflection may flip
// handedness. Resolve the inverse once in the offline mapping.
#define AXIS(v, n) ((n) < 0 ? -(v)[-(n)-1] : (v)[(n)-1])
float3 toWorld(float3 v){
    return float3(AXIS(v,WORLD_X),AXIS(v,WORLD_Y),AXIS(v,WORLD_Z));
}
float3 toSensor(float3 v){
    return float3(AXIS(v,SENSOR_X),AXIS(v,SENSOR_Y),AXIS(v,SENSOR_Z));
}
float3 rotateJoint(float4 q,float3 v){
    float3 r=toSensor(v);
    return toWorld(r+2.0*cross(q.xyz,cross(q.xyz,r)+q.w*r));
}

[shader("compute")]
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    uint i=id.x;
    uint a=baseAddress(i);
    float4 x=asfloat(base.Load4(a)), y=asfloat(base.Load4(a+16u));
    float4 z=asfloat(base.Load4(a+32u)), t=asfloat(base.Load4(a+48u));
    uint link=route[i].x;
    if(link!=0xffffffffu){
        uint row=rows[route[i].y]-1u;
        if(row<packetsCount()){
            uint addr=packetsAddress(row);
            float3 p=asfloat(packets.Load3(addr+POSITION_OFFSET));
            float4 q=asfloat(packets.Load4(addr+ROTATION_OFFSET));
            float n=dot(q,q);
            bool ok=true;
#ifdef VALID_OFFSET
            ok=packets.Load(addr+VALID_OFFSET)==1u;
#endif
            ok=ok&&all((asuint(q)&0x7f800000u)!=0x7f800000u)&&n>1e-12&&n<1e12;
            ok=ok&&all((asuint(p)&0x7f800000u)!=0x7f800000u);
            float4 origin=table[link].origin;
            float3 shift=toWorld(p-origin.xyz)*origin.w;
            if(ok&&all(abs(shift)<1e6)){
                q*=rsqrt(n);
                float4 b=table[link].inverse;
                q=float4(q.xyz*b.w+b.xyz*q.w+cross(q.xyz,b.xyz),q.w*b.w-dot(q.xyz,b.xyz));
                float3 pivot=table[link].pivot.xyz;
                float3 root=x.xyz*pivot.x+y.xyz*pivot.y+z.xyz*pivot.z+t.xyz;
                x.xyz=rotateJoint(q,x.xyz);
                y.xyz=rotateJoint(q,y.xyz);
                z.xyz=rotateJoint(q,z.xyz);
                t.xyz=all(q.xyz==0.0)?t.xyz+shift:root+shift+rotateJoint(q,t.xyz-root);
            }
        }
    }
    result[i].c0=x; result[i].c1=y; result[i].c2=z; result[i].c3=t;
}
