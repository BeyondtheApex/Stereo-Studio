// Read the exact instance count emitted by the indexed and non-indexed
// visibility kernels. Zero survivors, including overflow, issue zero work.
[[vk::binding(0,0)]] StructuredBuffer<uint> visibleDraw;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> grid;
struct Packing {uint rows;};
[[vk::push_constant]] ConstantBuffer<Packing> pack;

[shader("compute")]
[numthreads(1,1,1)]
void meshCommand() {
    const uint count=visibleDraw[1];
    grid[0]=count/pack.rows+uint(count%pack.rows!=0);
    grid[1]=1;
    grid[2]=1;
}
