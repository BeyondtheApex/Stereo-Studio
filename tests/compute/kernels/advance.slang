[[vk::binding(0, 0)]] RWStructuredBuffer<uint> state;
[[vk::binding(1, 0)]] RWByteAddressBuffer raw;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    state[0] += 1u;
    raw.Store(0,raw.Load(0)+state[0]);
}
