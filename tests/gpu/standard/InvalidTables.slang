// These are valid Slang interfaces outside the sampled-image table contract.
[[vk::binding(0,0)]] StructuredBuffer<uint> storageTables[4];
[[vk::binding(1,0)]] Texture2D<float4> oversized[4097];
[[vk::binding(2,0)]] RWTexture2D<float4> storageImages[8];

[shader("fragment")]
float4 wrongKind(float4 p:SV_Position):SV_Target0 {
    return float4(float(storageTables[0][uint(p.x)]));
}
[shader("fragment")]
float4 tooMany(float4 p:SV_Position):SV_Target0 {
    return oversized[4096].Load(int3(int2(p.xy),0));
}
[shader("compute")]
[numthreads(1,1,1)]
void mutableImages(uint3 index:SV_DispatchThreadID) {
    storageImages[4][index.xy]=1.;
}
