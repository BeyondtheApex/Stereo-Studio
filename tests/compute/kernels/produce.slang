[[vk::binding(0, 0)]] [[vk::image_format("r32ui")]] Texture2DArray<uint> seed;
[[vk::binding(1, 0)]] [[vk::image_format("r32ui")]] RWTexture2DArray<uint> dst;

[shader("compute")]
[numthreads(4,4,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=9||id.y>=5)return;
    dst[id]=3u*seed.Load(int4(id,0))+id.z*17u;
}
