// Each cell contributes two non-indexed triangles. Both paths execute this
// same deformation when the stream version changes.
[[vk::binding(0,0)]] RWStructuredBuffer<float4> positions;
[[vk::push_constant]] ConstantBuffer<uint4> grid;

[shader("compute")]
[numthreads(64,1,1)]
void makeGrid(uint3 lane : SV_DispatchThreadID) {
    uint i = lane.x;
    if (i >= grid.x * grid.y) return;
    float2 step = rcp(float2(grid.xy));
    float2 p = float2(i % grid.x, i / grid.x) * step;
    const float2 corners[6] = {float2(0,0), float2(1,0), float2(0,1),
                               float2(0,1), float2(1,0), float2(1,1)};
    for (int k = 0; k < 6; ++k)
        positions[6 * i + k] = float4(p + corners[k] * step, asfloat(grid.z), 1);
}
