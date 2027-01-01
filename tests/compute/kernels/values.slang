[[vk::binding(0, 0)]] [[vk::image_format("r32i")]] RWTexture2D<int> signedData;
[[vk::binding(1, 0)]] [[vk::image_format("r32f")]] RWTexture2D<float> channel;
[[vk::binding(2, 0)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> frame;

[shader("compute")]
[numthreads(4,4,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=7||id.y>=3)return;
    int n=int(id.x+7*id.y)-10;
    signedData[id.xy]=n;
    channel[id.xy]=float(n)*.125;
    frame[id.xy]=float4(float(id.x&1),float(id.y&1),1,1);
}
