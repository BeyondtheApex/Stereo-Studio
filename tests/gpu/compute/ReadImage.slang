[[vk::binding(0,0)]] [[vk::image_format("r32ui")]] RWTexture2D<uint> readLayer;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> values;
[shader("compute")]
[numthreads(4,4,1)]
void extract(uint3 id:SV_DispatchThreadID){
    if(id.x>=8||id.y>=4)return;
    values[id.y*8+id.x]=readLayer[id.xy];
}
