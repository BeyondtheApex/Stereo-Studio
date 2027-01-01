#include "../../../../shaders/standard/Records.slangh"

[[vk::binding(0,0)]] StructuredBuffer<GeometryVertex> geometry;
[[vk::binding(1,0)]] StructuredBuffer<Instance> instances;
[[vk::binding(2,0)]] StructuredBuffer<Camera> views;
[[vk::binding(3,0)]] StructuredBuffer<uint2> visible;
[[vk::binding(4,0)]] StructuredBuffer<uint> command;
[[vk::binding(5,0)]] StructuredBuffer<uint> triangles;
[[vk::binding(6,0)]] StructuredBuffer<Parameters> materials;

struct Vertex {
    float4 position : SV_Position;
    nointerpolation uint2 tag : TEXCOORD0;
};
Vertex tile(uint row,uint vertex,uint eye) {
    uint2 entry=visible[row];
    Instance item=instances[entry.x];
    float3 world=item.current.transform(geometry[vertex].position.xyz,1);
    Vertex outValue;
    outValue.position=(entry.y & (1u<<eye))!=0?views[eye].current.project(world):float4(4,4,0,1);
    outValue.tag=item.ids.xy;
    return outValue;
}
[shader("vertex")]
Vertex byIndex(uint vertex:SV_VulkanVertexID,uint row:SV_VulkanInstanceID,uint eye:SV_ViewID) {
    return tile(row,vertex,eye);
}

[shader("fragment")]
uint shade(Vertex value):SV_Target0 {
    return value.tag.y*4 + uint(materials[value.tag.x].base.x);
}

struct Range {uint first; uint rows;};
Range selectTiles(uint group) {
    Range r;
    r.first=group*8;
    r.rows=command[1];
    return r;
}
groupshared Range assignment;
[shader("amplification")]
[numthreads(1,1,1)]
void assign(uint3 group:SV_GroupID) {
    assignment=selectTiles(group.x);
    // Direct launches include padded groups. Emit zero child work if the
    // compacted prefix has already ended. Both cases have a proven bound.
    DispatchMesh(uint(assignment.first<assignment.rows),1,1,assignment);
}
Vertex pick(Range r,uint lane,uint eye){
    uint i=r.first+lane/4;
    Vertex v;
    v.position=float4(4,4,0,1);
    v.tag=0;
    if(i<r.rows)v=tile(i,lane%4,eye);
    return v;
}
uint3 assemble(uint lane) {
    uint first=(lane%2)*3;
    return (lane/2)*4+uint3(triangles[first],triangles[first+1],triangles[first+2]);
}
[shader("mesh")]
[outputtopology("triangle")]
[numthreads(32,1,1)]
void compact(uint lane:SV_GroupIndex,uint3 group:SV_GroupID,uint eye:SV_ViewID,
             out vertices Vertex points[32],out indices uint3 faces[16]) {
    SetMeshOutputCounts(32,16);
    points[lane]=pick(selectTiles(group.x),lane,eye);
    if(lane<16)faces[lane]=assemble(lane);
}
[shader("mesh")]
[outputtopology("triangle")]
[numthreads(32,1,1)]
void assigned(uint lane:SV_GroupIndex,in payload Range jobs,uint eye:SV_ViewID,
              out vertices Vertex points[32],out indices uint3 faces[16]) {
    SetMeshOutputCounts(32,16);
    points[lane]=pick(jobs,lane,eye);
    if(lane<16)faces[lane]=assemble(lane);
}
