[[vk::binding(0, 0)]] [[vk::image_format("r32ui")]] Texture2D<uint> inputLayer;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> values;
[[vk::binding(2, 0)]] [[vk::image_format("r32ui")]] Texture2DArray<uint> inputArray;

[shader("compute")]
[numthreads(4,4,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=9||id.y>=5)return;
    uint single=inputLayer.Load(int3(id.xy,0));
    uint a=inputArray.Load(int4(id.xy,0,0));
    uint b=inputArray.Load(int4(id.xy,1,0));
    values[id.x+id.y*9u]=3u*a+5u*b+7u*single+1000u;
}
