[[vk::binding(0,0)]] RaytracingAccelerationStructure world;
[[vk::binding(1,0)]] RWStructuredBuffer<uint4> rows;

[shader("compute")]
[numthreads(8,1,1)]
void probeRay(uint3 id:SV_DispatchThreadID){
    uint i=id.x;
    RayDesc ray;
    float x=i==1 || i==2?.875:i==3?-.28:i==5?3.0:-.125;
    ray.Origin=float3(x,1.395,0.);
    ray.Direction=float3(0.,0.,i==6?-1.:1.);
    ray.TMin=0.;
    ray.TMax=i==7?.5:2.;
    uint mask=i==1?2u:i==4?0u:1u;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(world,RAY_FLAG_NONE,mask,ray);
    while(q.Proceed()){}
    uint4 result=0xffffffffu;
    if(q.CommittedStatus()==COMMITTED_TRIANGLE_HIT)
        result=uint4(q.CommittedInstanceID(),q.CommittedPrimitiveIndex(),
                     asuint(q.CommittedRayT()),q.CommittedInstanceIndex());
    rows[i]=result;
}
