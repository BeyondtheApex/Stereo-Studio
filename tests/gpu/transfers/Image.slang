[[vk::binding(0,0)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> target;

[shader("compute")]
[numthreads(8,8,1)]
void processImage(uint3 lane : SV_DispatchThreadID) {
    uint width, height;
    target.GetDimensions(width,height);
    if (lane.x >= width || lane.y >= height) return;
    float4 p = target[lane.xy];
    target[lane.xy] = float4(1.0-p.r,p.b,p.g,p.a);
}
