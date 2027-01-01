[[vk::binding(2,0)]] RWStructuredBuffer<uint> commands;
[shader("compute")]
[numthreads(1,1,1)]
void issue(){
    // Offset 4 exercises alignment prefixes in the internal validators.
    const uint words[28]={99, 2,1,1, 3,1,1, 0,1,1,
                          3,1,0,0, 3,2,0,0,
                          3,1,3,0,0, 3,1,0,0,0};
    for(uint i=0;i<28;++i)commands[i]=words[i];
}
struct Transform {
    uint scale;
    uint bias;
};
[[vk::push_constant]] ConstantBuffer<Transform> params;
[[vk::binding(0,0)]] StructuredBuffer<uint> values;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> result;

// Arithmetic only. Both storage interfaces remain uint32.
[shader("compute")]
[numthreads(4,1,1)]
void narrow(uint3 index:SV_DispatchThreadID){
    uint16_t x=uint16_t(values[index.x]);
    half y=half(x+uint16_t(1))*half(1.5);
    result[index.x]=uint(y);
}

[shader("compute")]
[numthreads(16,1,1)]
void apply(uint3 index:SV_DispatchThreadID) {
    uint count,stride;
    result.GetDimensions(count,stride);
    if(index.x<count) result[index.x]=values[index.x]*params.scale+params.bias;
}

[shader("compute")]
[numthreads(16,1,1)]
void patch(uint3 index:SV_DispatchThreadID) {
    uint count,stride;
    result.GetDimensions(count,stride);
    if(index.x<count)result[index.x]=result[index.x]*params.scale+params.bias;
}
