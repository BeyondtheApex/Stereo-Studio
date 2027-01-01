struct Bounds { uint active; };
[[vk::push_constant]] ConstantBuffer<Bounds> limits;
#if defined(LOWER)
[[vk::binding(6)]]
#else
[[vk::binding(1)]]
#endif
RWStructuredBuffer<uint> results;
[[vk::binding(5)]] Texture2D<float4> pages[];

[shader("compute")]
[numthreads(1,1,1)]
void probe(uint3 id:SV_DispatchThreadID) {
    uint index=id.x;
    if(index>=limits.active){
        results[index]=0xffffu;
        return;
    }
    float value=pages[NonUniformResourceIndex(index)].Load(int3(0,0,0)).r;
    results[index]=uint(round(value*255));
}
