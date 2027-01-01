// One dispatch reads a borrowed buffer and two layers of a mip. A second
// consumes the image as a single layer. Host tests check every written texel.
[[vk::binding(0,0)]] StructuredBuffer<uint> input;
[[vk::binding(1,0)]] [[vk::image_format("r32ui")]] RWTexture2DArray<uint> field;
[[vk::binding(2,0)]] [[vk::image_format("r32ui")]] RWTexture2D<uint> copy;
[shader("compute")]
[numthreads(4,4,1)]
void accumulate(uint3 id:SV_DispatchThreadID){
    if(id.x>=8||id.y>=4||id.z>=2)return;
    const uint value=field[id]+input[0]+id.x+id.y*8+id.z*32;
    field[id]=value;
    if(id.z==0u)copy[id.xy]=value+7;
}
