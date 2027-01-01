// Orthographic probes over the same per-eye tile grid as the standard pass.
// The first eye skips a quarter of the cells, the second can see those tiles.
[[vk::binding(0,0)]] RaytracingAccelerationStructure root;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> probe;
[[vk::binding(2,0)]] StructuredBuffer<uint> history;
[[vk::binding(3,0)]] RWStructuredBuffer<uint> signal;
[[vk::binding(4,0)]] StructuredBuffer<uint> checks;
[[vk::binding(5,0)]] StructuredBuffer<uint> results;
[[vk::binding(6,0)]] Texture2DArray<uint> raster;
[[vk::binding(7,0)]] Texture2DArray<float4> base;
[[vk::binding(8,0)]] Texture2DArray<uint> identity;
[[vk::binding(9,0)]] Texture2DArray<float> depth;

uint offsetOf(uint3 p) { return (p.z*18+p.y)*32+p.x; }
float2 pointOf(uint2 p) {
    return float2(p)+float2((p.x+p.y)%4==0?.875:.5,.5);
}
RayDesc testRay(uint3 p) {
    RayDesc ray;
    ray.Origin=float3(pointOf(p.xy)-float2(.25*p.z,0),0);
    ray.Direction=float3(0,0,1);
    ray.TMin=0;
    ray.TMax=1;
    return ray;
}
uint code(uint id,float z) { return id | (uint(round(z*16))<<16); }
uint observe(uint3 p) {
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(root,RAY_FLAG_NONE,255,testRay(p));
    while(q.Proceed()){}
    return q.CommittedStatus()==COMMITTED_TRIANGLE_HIT ? code(q.CommittedInstanceID(),q.CommittedRayT()) : 0;
}
[shader("compute")]
[numthreads(8,8,1)]
void inspectTile(uint3 p:SV_DispatchThreadID) {
    if(p.y<18)probe[offsetOf(p)]=observe(p);
}
[shader("fragment")]
uint queryTile(float4 p:SV_Position,uint eye:SV_ViewID):SV_Target0{
    return observe(uint3(uint2(p.xy),eye));
}

struct Hit {uint value;};
[shader("closesthit")]
void hitTile(inout Hit h,BuiltInTriangleIntersectionAttributes a) {
    h.value=code(InstanceID(),RayTCurrent());
}
[shader("miss")]
void missTile(inout Hit h) {h.value=0;}
[shader("raygeneration")]
void traceTile(){
    uint3 p=DispatchRaysIndex();
    uint index=offsetOf(p);
    Hit h;
    h.value=0xffffff;
    TraceRay(root,RAY_FLAG_NONE,255,0,0,0,testRay(p),h);
    uint old=history[index];
    uint age=(old&65535)==(h.value&65535)?min((old>>24)+1,255u):1;
    signal[index]=h.value|(age<<24);
}

// Expose exact packed values to the independent CPU check. The shade contains
// the streamed surface color, visible depth, probe occlusion and history age.
[shader("fragment")]
uint resolveTile(float4 pos:SV_Position,uint eye:SV_ViewID):SV_Target0 {
    uint width,height,layers;
    base.GetDimensions(width,height,layers);
    uint2 extent=uint2(width/32,height/18);
    uint2 tile=uint2(pos.xy)/extent;
    uint i=offsetOf(uint3(tile,eye));
    uint shot=results[i];
    int4 sampleAt=int4(uint2(pointOf(tile)*float2(extent)),eye,0);
    uint key=identity.Load(sampleAt);
    uint expected=key!=0?code(key,depth.Load(sampleAt)):0;
    if(checks[i]!=expected || raster.Load(int4(tile,eye,0))!=expected || (shot&0xffffff)!=expected)
        return 0xffffffff;
    int4 texel=int4(uint2(pos.xy),eye,0);
    uint2 color=uint2(round(saturate(base.Load(texel).rg)*255));
    return color.x|(color.y<<8)|(shot&0xffff0000);
}
