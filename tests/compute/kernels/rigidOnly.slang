struct StudioSamples {
    uint phaseBits;
    uint posesCount;
};
[[vk::push_constant]] ConstantBuffer<StudioSamples> args;
[[vk::binding(0,0)]] ByteAddressBuffer posesPrevious;
[[vk::binding(1,0)]] ByteAddressBuffer posesCurrent;
[[vk::binding(2,0)]] RWByteAddressBuffer posesOutput;

#include "sampling.slang"

[shader("compute")]
[numthreads(64,1,1)]
void sampleRecords(uint3 id:SV_DispatchThreadID){
    uint row=id.x;
    float phase=asfloat(args.phaseBits);
    if(row<args.posesCount){
        sampleRigid(posesPrevious,posesCurrent,posesOutput,row,phase);
        return;
    }
}
