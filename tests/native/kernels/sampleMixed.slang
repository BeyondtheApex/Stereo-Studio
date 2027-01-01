#include "publication.slangh"
struct StudioParams {
    STUDIO_PUBLICATION_ARGS(0)
    STUDIO_PUBLICATION_ARGS(1)
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_PUBLICATION(0, items)
STUDIO_PUBLICATION(1, bias)
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> counts;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint bytes;
    items.GetDimensions(bytes);
    uint n=itemsCount();
    counts[0]=bytes==(n==0 ? 4u : itemsAddress(0)+16u) ? n : 0xffu;
    if(biasCount()==1u)counts[0]+=bias.Load(biasAddress(0)+4u)<<8;
}
