[[vk::binding(0,0)]] StructuredBuffer<uint> length;
[[vk::binding(1,0)]] StructuredBuffer<uint4> settings;
[[vk::binding(2,0)]] RWStructuredBuffer<uint> request;
[[vk::binding(3,0)]] RWStructuredBuffer<uint4> transformed;
[[vk::binding(4,0)]] StructuredBuffer<uint4> rows;
[[vk::binding(5,0)]] StructuredBuffer<uint> status;
[[vk::binding(6,0)]] StructuredBuffer<uint4> visible;

[shader("compute")]
[numthreads(64,1,1)]
void prepareRows(uint i:SV_DispatchThreadID){
    uint capacity,stride;
    transformed.GetDimensions(capacity,stride);
    if(i==0)request[0]=settings[0].y!=0?capacity+1:min(length[0],settings[0].z);
    if(i<capacity)transformed[i]=0;
}

[shader("compute")]
[numthreads(64,1,1)]
void moveRows(uint i:SV_DispatchThreadID){
    if(i>=status[0])return;
    uint4 p=rows[i];
    p.w=((p.z^(p.w+settings[0].x))&2047)+1;
    transformed[i]=p;
}

struct View {
    uint2 extent;
    uint2 pitch;
};
[[vk::push_constant]] ConstantBuffer<View> view;
struct Vertex {
    float4 p:SV_Position;
    nointerpolation uint code:TEXCOORD0;
};
[shader("vertex")]
Vertex projectRows(uint v:SV_VulkanVertexID,uint i:SV_VulkanInstanceID,uint eye:SV_ViewID){
    Vertex result;
    if(i>=status[0]){
        result.p=float4(0,0,0,1);
        result.code=0;
        return result;
    }
    uint4 data=visible[i];
    uint2 corner=uint2(v==1||v==2||v==4,v==2||v==4||v==5);
    uint2 pixel=data.xy*view.pitch+uint2(1+eye*2,1)+corner*(view.pitch-uint2(4,2));
    result.p=float4(2.*float2(pixel)/float2(view.extent)-1.,.25,1.);
    result.code=data.z|(data.w<<16)|((eye+1)<<29);
    return result;
}
[shader("fragment")]
uint identifyRows(Vertex v):SV_Target0{return v.code;}
