// Deterministic motion producer for two independent skeletons. The last
// four shape lanes are the left/right sleeve corrections for both actors.
[[vk::binding(0,0)]] RWStructuredBuffer<float4x4> matrices;
[[vk::binding(1,0)]] RWStructuredBuffer<float> channels;

[shader("compute")]
[numthreads(64,1,1)]
void motion(uint row: SV_DispatchThreadID) {
    uint joints, weights, stride;
    matrices.GetDimensions(joints, stride);
    channels.GetDimensions(weights, stride);
    if (row < joints) {
        float x = row < joints / 2 ? .875f : .75f;
        matrices[row] = float4x4(x,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);
    }
    if (row < weights)
        channels[row] = row + 4 >= weights ? .5f : row == 0 ? .75f : 0.f;
}
