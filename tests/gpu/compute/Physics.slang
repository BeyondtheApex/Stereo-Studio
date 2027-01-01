// Test of a raw producer ABI. The first pass obtains its payload length from
// the bound descriptor. Neither pass receives the number of active rows.
[[vk::binding(0,0)]] ByteAddressBuffer source;
[[vk::binding(1,0)]] RWByteAddressBuffer destination;
[[vk::push_constant]] ConstantBuffer<uint4> params;

uint rows() {
    uint bytes;
    source.GetDimensions(bytes);
    return (bytes-params.x)/params.y;
}

[shader("compute")]
[numthreads(1,1,1)]
void physicalArgs() {
    uint count=rows();
    if(params.z!=0xffffffffu) {
        if(source.Load(params.z)!=0) count=0;
    }
    destination.Store4(0,uint4(count/params.w+uint(count%params.w!=0),1,1,count));
}

[shader("compute")]
[numthreads(64,1,1)]
void physicalRead(uint3 tid:SV_DispatchThreadID) {
    if(tid.x>=rows()) return;
    uint position=params.x+tid.x*params.y+params.z;
    destination.Store4(tid.x*16,uint4(source.Load3(position),params.w));
}
