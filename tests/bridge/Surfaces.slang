#include "../../shaders/solver.slangh"
[[vk::binding(0,0)]] ByteAddressBuffer poses;
[[vk::binding(1,0)]] StructuredBuffer<float4> fluid;
[[vk::binding(2,0)]] RWStructuredBuffer<uint4> proof;
[[vk::binding(3,0)]] StructuredBuffer<float4> deformable;
[[vk::binding(4,0)]] StructuredBuffer<SolverFeedback> feedback;

void copyHand(){
    SolverPose hand=solverHand(poses);
    proof[0]=asuint(hand.rotation);
    proof[1]=asuint(float4(hand.position,1));
}
[shader("compute")]
[numthreads(64,1,1)]
void surfaceProof(uint3 id:SV_DispatchThreadID){
    if(id.x==0){
        copyHand();
        SolverFeedback joint=feedback[0];
        proof[2]=uint4(asuint(joint.forceN),asuint(joint.torqueNm),joint.bodyId,joint.observed);
        proof[3]=uint4(joint.generation,joint.tick);
    }
    uint padCount,padStride,fluidCount,fluidStride;
    deformable.GetDimensions(padCount,padStride);
    fluid.GetDimensions(fluidCount,fluidStride);
    if(id.x<padCount)proof[4+id.x]=asuint(deformable[id.x]);
    if(id.x<fluidCount)proof[4+padCount+id.x]=asuint(fluid[id.x]);
}
[shader("compute")]
[numthreads(64,1,1)]
void liquidProof(uint3 id:SV_DispatchThreadID){
    if(id.x==0)copyHand();
    uint count,stride;
    fluid.GetDimensions(count,stride);
    if(id.x<count)proof[2+id.x]=asuint(fluid[id.x]);
}

[shader("compute")]
[numthreads(64,1,1)]
void reactionProof(uint3 id:SV_DispatchThreadID){
    if(id.x==0){
        SolverFeedback result=feedback[0];
        proof[0]=uint4(asuint(result.forceN),asuint(result.torqueNm),result.bodyId,result.observed);
        proof[1]=uint4(result.generation,result.tick);
    }
    uint count,stride;
    deformable.GetDimensions(count,stride);
    if(id.x<count)proof[2+id.x]=asuint(deformable[id.x]);
}
