#include "Cube.slangh"
[[vk::binding(0)]] RaytracingAccelerationStructure world;
[[vk::binding(1)]] StructuredBuffer<float4> lights;
[[vk::binding(2)]] RWStructuredBuffer<uint2> blocker;

// Bake a soft local contribution from a finite source. Trace from the
// luminous envelope past its housing. The regular transport pass retains
// the contact shadows, fine alpha-tested silhouettes and transmission.
[shader("compute")]
[numthreads(8,8,1)]
void bakeBlockers(uint3 t : SV_DispatchThreadID) {
    if(any(t.xy>=faceSide)) return;
    float4 lamp=lights[2*(t.z/6)];
    float2 uv=(float2(t.xy)-.5)*(2./(faceSide-2))-1;
    float3 dir=cubeRay(t.z%6,uv);
    float3 tangent=normalize(cross(dir,abs(dir.y)<.95 ? float3(0,1,0) : float3(1,0,0)));
    float3 bitangent=cross(dir,tangent);
    uint2 result=0;
    for(uint k=0;k<8;k++){
        float a=2.39996323*k;
        float3 disk=(tangent*cos(a)+bitangent*sin(a))*sqrt((k+.5)/8.);
        RayDesc ray;
        ray.Origin=lamp.xyz+disk*min(.19,.036*lamp.w);
        ray.TMin=clamp(lamp.w*.065,.115,.49);
        ray.Direction=normalize(dir+.045*disk);
        ray.TMax=lamp.w;
        RayQuery<RAY_FLAG_NONE> q;
        // Mask 1 contains the structural mesh, excluding glass, luminous
        // surfaces and decals. Non-opaque cutouts pass this diffuse lobe.
        q.TraceRayInline(world,RAY_FLAG_NONE,1,ray);
        while(q.Proceed()){}
        float depth=q.CommittedStatus()==COMMITTED_TRIANGLE_HIT ? q.CommittedRayT()/lamp.w : 1.;
        result[k/4] |= uint(round(saturate(depth)*255)) << ((k%4)*8);
    }
    blocker[t.z*faceArea+t.y*faceSide+t.x]=result;
}
