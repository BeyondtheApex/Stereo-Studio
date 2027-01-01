[[vk::binding(0, 0)]] [[vk::image_format("r32ui")]] RWTexture2D<uint> historyTex;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> counter;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint v=historyTex[id.xy]; counter[0]=v; historyTex[id.xy]=v+1u;
}
