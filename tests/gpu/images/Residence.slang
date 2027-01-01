[[vk::binding(0)]] Texture2D<float4> page;
[[vk::binding(1)]] SamplerState point;
[[vk::binding(2)]] RWStructuredBuffer<uint4> samples;

[shader("compute")]
[numthreads(1,1,1)]
void inspect(){
    uint width,height,levels;
    page.GetDimensions(0,width,height,levels);
    float2 uv=float2(.5,.5);
    uint first=uint(round(255*page.SampleLevel(point,uv,0).r));
    uint last=uint(round(255*page.SampleLevel(point,uv,levels-1).r));
    samples[0]=uint4(width,height,levels,first*256+last);
}
