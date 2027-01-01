[[vk::binding(0, 0)]] [[vk::image_format("rgba32f")]] Texture2D<float4> before;
[[vk::binding(1, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> small;
[[vk::binding(2, 0)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> unorm;

[shader("compute")]
[numthreads(4,4,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=7||id.y>=3)return;
    float4 c=before.Load(int3(id.xy,0));
    small[id.xy]=c;unorm[id.xy]=c;
}
