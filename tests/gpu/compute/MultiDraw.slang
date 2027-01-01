// Every test case writes GPU-owned arguments, count and uint32 indices.
// Padding separates the exposed ranges from both descriptor and row origins.
[[vk::binding(0,0)]] RWStructuredBuffer<uint> raw;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> indices;
[[vk::binding(2,0)]] RWStructuredBuffer<uint> counts;
struct Request { uint4 fields; uint4 injection; };
[[vk::push_constant]] ConstantBuffer<Request> spec;

[shader("compute")]
[numthreads(64,1,1)]
void generateBatch(uint3 tid:SV_DispatchThreadID) {
    uint i=tid.x;
    uint n=spec.fields.x;
    if(i>=n)return;
    if(i==0) {
        raw[0]=spec.fields.y;
        indices[0]=counts[0]=0xffffffffu;
        counts[1]=spec.fields.y;
    }
    bool indexed=spec.fields.z!=0;
    uint instance=i&spec.fields.w;
    uint base=spec.injection.z;
    uint fault=i==spec.injection.x?spec.injection.y:0;
    uint dst=1+8*i;
    uint vertices=(fault==5)?0xffffffffu:(fault==6?0u:6u);
    if(spec.injection.w!=0&&i>=spec.fields.y)vertices=0;
    raw[dst]=vertices;
    raw[dst+1]=fault==2?0xffffffffu:1u;
    raw[dst+2]=fault==1?0xffffffffu:6*i;
    uint first=fault==7?1u:(fault==8?0xffffffffu:instance);
    raw[dst+3]=indexed?(fault==4?0x80000000u:0u-base):first;
    raw[dst+4]=indexed?first:0xffffffffu;
    raw[dst+5]=raw[dst+6]=raw[dst+7]=0xffffffffu;
    for(uint j=0;j<6;++j)indices[1+6*i+j]=(j==5&&fault==3)?0xffffffffu:6*i+j+base;
}

struct Varying {
    float4 position:SV_Position;
    float4 color:COLOR0;
};
[shader("vertex")]
Varying batchVertex(uint vertex:SV_VulkanVertexID,uint instance:SV_VulkanInstanceID,uint eye:SV_ViewID) {
    // Six vertices cover exactly one 64x64 pixel. Encode eye and instance
    // independently of the vertex slot for the CPU image oracle.
    uint slot=vertex/6;
    uint corner=vertex%6;
    float2 delta=float2(float(corner==1||corner==2||corner==4),
                        float(corner==2||corner==4||corner==5));
    float2 pixel=float2(slot%64,slot/64)+delta;
    Varying result;
    result.position=float4(pixel/32.0-1,0,1);
    result.color=float4(float(eye==0),float(eye==1),float(instance!=0),1);
    return result;
}
[shader("fragment")]
float4 batchFragment(Varying input):SV_Target { return input.color; }
