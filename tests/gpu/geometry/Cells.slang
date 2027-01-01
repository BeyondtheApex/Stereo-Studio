struct Vertex {
    float4 position : SV_Position;
    nointerpolation uint material : TEXCOORD0;
};
struct Config { uint width; };
[[vk::push_constant]] ConstantBuffer<Config> grid;
Vertex corner(uint cell,uint id) {
    uint2 p = uint2(cell % grid.width, cell / grid.width);
    uint2 delta = uint2(id & 1, id >> 1);
    Vertex v;
    v.position = float4(float2(p + delta) * (2.0 / grid.width) - 1.0, 0.5, 1.0);
    v.material = (cell * 13 + p.y * 7) & 31;
    return v;
}

[shader("vertex")]
Vertex gridVertex(uint vertex : SV_VulkanVertexID) {
    static const uint indices[6] = { 0,1,2,2,1,3 };
    return corner(vertex / 6, indices[vertex % 6]);
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(32, 1, 1)]
void gridMesh(uint lane : SV_GroupIndex, uint3 group : SV_GroupID,
              out vertices Vertex points[128], out indices uint3 triangles[64]) {
    SetMeshOutputCounts(128,64);
    uint cell = group.x * 32 + lane;
    uint first = lane * 4;
    for (uint i = 0; i < 4; ++i) points[first + i] = corner(cell, i);
    triangles[lane*2] = first + uint3(0,1,2);
    triangles[lane*2+1] = first + uint3(2,1,3);
}
