struct Constant { float4 value; };
[[vk::binding(0,0)]] ConstantBuffer<Constant> palette;
[[vk::binding(1,0)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> paint;

[shader("compute")]
[numthreads(1,1,1)]
void seed() {
    paint[uint2(0,0)] = palette.value;
}

// Two different uniform buffers count once per stage and twice in the set.
// A shared storage binding counts once in the set, including both stages.
[[vk::binding(2,0)]] ConstantBuffer<Constant> shift;
[[vk::binding(3,0)]] StructuredBuffer<float4> sharedRows;
[[vk::binding(4,0)]] StructuredBuffer<float4> multiplier;
[[vk::binding(5,0)]] Texture2D<float4> source;
[[vk::binding(6,0)]] SamplerState pointSampler;

[shader("vertex")]
float4 vertexMain(uint index : SV_VertexID) : SV_Position {
    float2 pt = float2(index==1 ? 3 : -1, index==2 ? 3 : -1);
    return float4(pt + shift.value.xy + sharedRows[0].xy, 0, 1);
}

[shader("fragment")]
float4 fragmentMain() : SV_Target0 {
    float4 texel = source.SampleLevel(pointSampler, float2(.5,.5), 0);
    return palette.value * multiplier[0] * texel + sharedRows[0];
}
