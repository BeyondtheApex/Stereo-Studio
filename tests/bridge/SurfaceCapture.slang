#include "../../shaders/solver.slangh"
[[vk::binding(0,0)]] ByteAddressBuffer poses;
[[vk::binding(1,0)]] StructuredBuffer<float4> fluid;
[[vk::binding(2,0)]] RWStructuredBuffer<uint4> history;
[[vk::binding(3,0)]] StructuredBuffer<float4> deformable;
[[vk::binding(4,0)]] StructuredBuffer<SolverFeedback> loads;

[shader("compute")]
[numthreads(64,1,1)]
void capture(uint3 id:SV_DispatchThreadID){
    SolverFeedback reaction=loads[0];
    uint n,m,total,stride;
    deformable.GetDimensions(n,stride);
    fluid.GetDimensions(m,stride);
    history.GetDimensions(total,stride);
    uint width=4+n+m;
    if(reaction.tick.y!=0||reaction.tick.x>=total/width)return;
    uint start=reaction.tick.x*width;
    if(id.x==0){
        SolverPose hand=solverHand(poses);
        history[start]=asuint(hand.rotation);
        history[start+1]=asuint(float4(hand.position,1));
        history[start+2]=uint4(asuint(reaction.forceN),asuint(reaction.torqueNm),reaction.bodyId,reaction.observed);
        history[start+3]=uint4(reaction.generation,reaction.tick);
    }
    if(id.x<n)history[start+4+id.x]=asuint(deformable[id.x]);
    if(id.x<m)history[start+4+n+id.x]=asuint(fluid[id.x]);
}
