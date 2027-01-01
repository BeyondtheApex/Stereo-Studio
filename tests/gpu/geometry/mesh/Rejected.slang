[[vk::binding(4,0)]] StructuredBuffer<uint> command;

// The producer uses the same eight bytes as Range but not its scalar ABI.
struct Incompatible {int first;uint rows;};
groupshared Incompatible assignment;
[shader("amplification")]
[numthreads(1,1,1)]
void wrongPayload(uint3 group:SV_GroupID) {
    assignment.first=int(group.x);
    assignment.rows=command[1];
    DispatchMesh(1,1,1,assignment);
}

// A shader-controlled dynamic child grid needs a separate proof of bounds.
struct Range {uint first;uint rows;};
groupshared Range jobs;
[shader("amplification")]
[numthreads(1,1,1)]
void dynamicChild(uint3 group:SV_GroupID) {
    jobs.first=group.x;
    jobs.rows=command[1];
    DispatchMesh(command[1],1,1,jobs);
}
