#include "publication.slangh"
#include "solver.slangh"
struct StudioParams {
    STUDIO_PUBLICATION_ARGS(0)
    STUDIO_PUBLICATION_ARGS(1)
    STUDIO_PUBLICATION_ARGS(2)
    STUDIO_PUBLICATION_ARGS(3)
    STUDIO_PUBLICATION_ARGS(4)
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
STUDIO_PUBLICATION(0, points)
STUDIO_PUBLICATION(1, current)
STUDIO_PUBLICATION(2, palette)
STUDIO_PUBLICATION(3, morphs)
STUDIO_PUBLICATION(4, records)
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> dispatchArgs;
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> command;

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint n=pointsCount();
    if(!solverPositionLayout(args.studioInput0Stride)||args.studioInput0Stride!=args.studioInput1Stride||
       n!=currentCount()) n=0u;
    uint weightBytes;
    morphs.GetDimensions(weightBytes);
    if(paletteCount()!=82u || morphsCount()!=16u || weightBytes!=64u || recordsCount()!=n ||
       args.studioInput4Stride!=args.studioInput1Stride) n=0u;
    if(n>0u){
        float4 first=asfloat(palette.Load4(paletteAddress(0)+48u));
        float4 last=asfloat(palette.Load4(paletteAddress(81u)+48u));
        float v=asfloat(morphs.Load(morphsAddress(15u)));
        if(!all(isfinite(first)) || !all(isfinite(last)) || !isfinite(v) ||
           abs(first.w-1.0)>0.0001 || abs(last.w-1.0)>0.0001) n=0u;
        else if(any(solverPosition(records,recordsAddress(n-1u),args.studioInput4Stride)!=
                    solverPosition(current,currentAddress(n-1u),args.studioInput1Stride))) n=0u;
    }
    dispatchArgs[0]=n/64u+uint(n%64u!=0u);
    dispatchArgs[1]=1u;
    dispatchArgs[2]=1u;
    command[0]=3u*n;
    command[1]=1u;
    command[2]=0u;
    command[3]=0u;
}
