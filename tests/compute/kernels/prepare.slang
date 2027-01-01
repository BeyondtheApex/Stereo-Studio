#include "publication.slangh"
#include "solver.slangh"
struct StudioParams {
    STUDIO_PUBLICATION_ARGS(0)
    STUDIO_PUBLICATION_ARGS(1)
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_PUBLICATION(0, points)
STUDIO_PUBLICATION(1, current)
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> dispatchArgs;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> command;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint n=pointsCount();
    if(!solverPositionLayout(args.studioInput0Stride)||args.studioInput0Stride!=args.studioInput1Stride||
       n!=currentCount()) n=0u;
    dispatchArgs[0]=n/64u+uint(n%64u!=0u);
    dispatchArgs[1]=1u;
    dispatchArgs[2]=1u;
    command[0]=3u*n;
    command[1]=1u;
    command[2]=0u;
    command[3]=0u;
}
