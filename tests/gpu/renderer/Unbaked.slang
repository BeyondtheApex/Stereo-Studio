// A valid module with the same bindings as Numbers.apply, but its defaults
// could still be changed at pipeline creation. Offline plans require baked code.
struct Transform {
    uint scale;
    uint bias;
};
[[vk::constant_id(1)]] const uint offset = 1;
[[vk::push_constant]] ConstantBuffer<Transform> params;
[[vk::binding(0,0)]] StructuredBuffer<uint> values;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> result;
[shader("compute")]
[numthreads(16,1,1)]
void apply(uint3 index:SV_DispatchThreadID) {
    uint count,stride;
    result.GetDimensions(count,stride);
    if(index.x<count)result[index.x]=values[index.x]*params.scale+params.bias+offset;
}
