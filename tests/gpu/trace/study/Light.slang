// Independent light field consumed by the ray-generation program. All
// routes evaluate the same number of lights for the same pixel grid.
[[vk::binding(0,0)]] RWStructuredBuffer<uint> illumination;
[[vk::push_constant]] ConstantBuffer<uint4> field;

[shader("compute")]
[numthreads(8,8,1)]
void lightField(uint3 lane : SV_DispatchThreadID) {
    if (any(lane.xy >= field.xy)) return;
    float2 p = (float2(lane.xy) + 0.5) / float2(field.xy);
    float3 normal = normalize(float3(p - 0.5, 1));
    float3 color = 0;
    for (uint i = 0; i < field.z; ++i) {
        float2 center = (float2(i % 8u, i / 8u) + 0.5) / float2(8,4);
        float3 delta = float3(center - p, 0.15);
        float distance = dot(delta,delta);
        float cosine = max(0.0, dot(normal,delta) * rsqrt(distance));
        color += float3(center, 1-center.x) * cosine / (1+64*distance);
    }
    uint3 rgb = uint3(255 * saturate(color * 0.4));
    illumination[lane.x + field.x * lane.y] = rgb.x | (rgb.y << 8) | (rgb.z << 16);
}
