struct StudioSamples {
    uint phaseBits;
    uint rigidCount;
    uint deformableCount;
    uint fluidCount;
    uint power;
};
[[vk::push_constant]] ConstantBuffer<StudioSamples> args;
[[vk::binding(0,0)]] ByteAddressBuffer rigidPrevious;
[[vk::binding(1,0)]] ByteAddressBuffer rigidCurrent;
[[vk::binding(2,0)]] RWByteAddressBuffer rigidOutput;
[[vk::binding(3,0)]] ByteAddressBuffer deformablePrevious;
[[vk::binding(4,0)]] ByteAddressBuffer deformableCurrent;
[[vk::binding(5,0)]] RWByteAddressBuffer deformableOutput;
[[vk::binding(6,0)]] ByteAddressBuffer fluidPrevious;
[[vk::binding(7,0)]] ByteAddressBuffer fluidCurrent;
[[vk::binding(8,0)]] RWByteAddressBuffer fluidOutput;

#include "sampling.slang"

[shader("compute")]
[numthreads(32,1,1)]
void easePairs(uint3 id:SV_DispatchThreadID){
    uint row=id.x;
    float phase=asfloat(args.phaseBits);
    if(row<args.rigidCount){
        sampleRigid(rigidPrevious,rigidCurrent,rigidOutput,row,(args.power==2 ? phase*phase : phase));
        return;
    }
    row-=args.rigidCount;
    if(row<args.deformableCount){
        samplePoint(deformablePrevious,deformableCurrent,deformableOutput,row,(args.power==2 ? phase*phase : phase));
        return;
    }
    row-=args.deformableCount;
    if(row<args.fluidCount){
        samplePoint(fluidPrevious,fluidCurrent,fluidOutput,row,(args.power==2 ? phase*phase : phase));
        return;
    }
}
