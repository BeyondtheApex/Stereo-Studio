[[vk::binding(0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> color;
[[vk::binding(1)]] [[vk::image_format("r32f")]] RWTexture2D<float> depth;
[[vk::binding(2)]] [[vk::image_format("rg16f")]] RWTexture2D<float2> motion;
[[vk::binding(3)]] [[vk::image_format("r8")]] RWTexture2D<float> reactive;

[[vk::binding(4)]] StructuredBuffer<float4> frame;
[shader("compute")]
[numthreads(8,8,1)]
void calibration(uint3 tid:SV_DispatchThreadID){
    uint2 p=tid.xy;
    float2 xy=float2(p)+.5+frame[2].xy;
    color[p]=float4(xy/float2(1280,720),.5+.32*sin(1.55*xy.x+.63*xy.y),1);
    depth[p]=.92;motion[p]=0;reactive[p]=0;
}
