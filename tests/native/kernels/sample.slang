#include "publication.slangh"
struct StudioParams {
    STUDIO_PUBLICATION_ARGS(0)
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_PUBLICATION(0, items)
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> counts;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint bytes;
    items.GetDimensions(bytes);
    uint n=itemsCount();
    counts[0]=bytes==(n==0 ? 4u : itemsAddress(0)+16u) ? n : 0xffu;
}
