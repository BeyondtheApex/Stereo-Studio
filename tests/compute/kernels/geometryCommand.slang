struct StudioParams {
    uint fixedTick;
    uint amount;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> counter;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> commands;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    counter[0] = args.fixedTick != 0 ? args.fixedTick : counter[0] + 1u;
    commands[0] = 0xfadeu;
    commands[1] = args.amount;
    commands[2] = 1u;
    commands[3] = 0u;
    commands[4] = 0u;
    commands[5] = 0u;
}
