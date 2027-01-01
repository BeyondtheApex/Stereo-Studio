struct StudioSamples {
    uint phaseBits;
    uint particlesCount;
};
[[vk::push_constant]] ConstantBuffer<StudioSamples> args;
[[vk::binding(0,0)]] ByteAddressBuffer particlesPrevious;
[[vk::binding(1,0)]] ByteAddressBuffer particlesCurrent;
[[vk::binding(2,0)]] RWByteAddressBuffer particlesOutput;

#include "sampling.slang"

[shader("compute")]
[numthreads(64,1,1)]
void sampleRecords(uint3 id:SV_DispatchThreadID){
    uint row=id.x;
    float phase=asfloat(args.phaseBits);
    if(row<args.particlesCount){
        samplePoint(particlesPrevious,particlesCurrent,particlesOutput,row,phase);
        return;
    }
}
