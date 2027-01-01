#include "../../shaders/solver.slangh"
[[vk::binding(0,0)]] ByteAddressBuffer poses;
[[vk::binding(1,0)]] StructuredBuffer<SolverFeedback> feedback;
[[vk::binding(2,0)]] RWStructuredBuffer<uint4> proof;
void writePose() {
    SolverPose hand=solverHand(poses);
    proof[0]=asuint(hand.rotation);
    proof[1]=asuint(float4(hand.position,1));
}
[shader("compute")]
[numthreads(1,1,1)]
void inspect(){
    writePose();
    SolverFeedback joint=feedback[0];
    proof[2]=uint4(asuint(joint.forceN),asuint(joint.torqueNm),joint.bodyId,joint.observed);
    proof[3]=uint4(joint.generation,joint.tick);
}
[shader("compute")]
[numthreads(1,1,1)]
void poseOnly(){writePose();}
