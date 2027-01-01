#include "../../../shaders/standard/Records.slangh"
#include "../../../shaders/solver.slangh"
[[vk::binding(0,0)]] StructuredBuffer<Instance> stage;
[[vk::binding(1,0)]] ByteAddressBuffer poses;
[[vk::binding(2,0)]] RWStructuredBuffer<Instance> result;
[[vk::binding(3,0)]] StructuredBuffer<float4> tint;

// A project can consume the solver directly. No host-side projection, pose
// copy, CPU simulation read or physics type in the renderer is involved.
SolverPose selectedPose(ByteAddressBuffer source){return solverPoseAt(source,0);}
[shader("compute")]
[numthreads(1,1,1)]
void attach(uint row:SV_DispatchThreadID){
    Instance object=stage[row];
    object.tint*=tint[object.ids.y-101];
    if(object.ids.z!=0){
        SolverPose selected=selectedPose(poses);
        object.current.x.w+=selected.position.x;
        object.previous.x.w+=selected.position.x;
    }
    result[row]=object;
}
