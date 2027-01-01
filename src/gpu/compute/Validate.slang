// Only this engine-owned kernel can bind an aligned prefix of its input.
// limits.w is the first accessible word in the descriptor. No user SPIR-V
// receives the prefix. The graph tracks the exact 12 bytes read.
[[vk::binding(0,0)]] StructuredBuffer<uint> source;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> checked;
[[vk::push_constant]] ConstantBuffer<uint4> limits;

[shader("compute")]
[numthreads(1,1,1)]
void validateIndirect() {
    uint i=limits.w;
    uint3 groups=uint3(source[i],source[i+1],source[i+2]);
    bool over=any(groups>limits.xyz);
    checked[0]=over ? 0u : groups.x;
    checked[1]=over ? 1u : groups.y;
    checked[2]=over ? 1u : groups.z;
    checked[3]=over ? 1u : 0u;
}
