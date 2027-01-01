// All inputs use linear color. The alpha channel of the history image
// carries the effective sample count. An all-zero image starts a new history.
[[vk::binding(0,0)]] Texture2D<float4> sampleColor;
[[vk::binding(1,0)]] Texture2D<float4> previous;
[[vk::binding(2,0)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> destination;

[shader("compute")]
[numthreads(8,8,1)]
void accumulate(uint3 lane : SV_DispatchThreadID) {
    uint width, height;
    destination.GetDimensions(width,height);
    if (lane.x >= width || lane.y >= height) return;
    int3 p = int3(lane.xy,0);
    float4 history = previous.Load(p);
    float3 value = sampleColor.Load(p).rgb;
    float count = min(history.a + 1.0, 16777216.0);
    destination[lane.xy] = float4(history.rgb + (value-history.rgb) / count,count);
}

// Use unfiltered shading as the guide. Exclude silhouette crossings and
// continuously reduce contributions from radiometrically different surfaces.
[[vk::binding(3,0)]] Texture2D<float4> guide;
[[vk::binding(4,0)]] Texture2D<float4> radiance;

[shader("compute")]
[numthreads(8,8,1)]
void denoise(uint3 lane : SV_DispatchThreadID) {
    uint width, height;
    destination.GetDimensions(width,height);
    if (lane.x >= width || lane.y >= height) return;
    int2 p = int2(lane.xy);
    float4 center = guide.Load(int3(p,0));
    float3 sum = 0;
    float total = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            int2 q = p + int2(dx,dy);
            if (any(q < 0) || any(q >= int2(width,height))) continue;
            float4 near = guide.Load(int3(q,0));
            if ((near.a > 0) != (center.a > 0)) continue;
            float3 difference = near.rgb - center.rgb;
            float spatial = (dx == 0 ? 2.0 : 1.0) * (dy == 0 ? 2.0 : 1.0);
            float weight = spatial / (1.0 + 32.0 * dot(difference,difference));
            sum += radiance.Load(int3(q,0)).rgb * weight;
            total += weight;
        }
    }
    destination[lane.xy] = float4(sum / total,center.a);
}

struct Mix { float weight; };
[[vk::push_constant]] ConstantBuffer<Mix> blend;

[shader("fragment")]
float4 compose(float4 position : SV_Position) : SV_Target0 {
    int3 p = int3(int2(position.xy),0);
    float4 base = guide.Load(p);
    float3 traced = radiance.Load(p).rgb;
    return float4(lerp(base.rgb,traced,saturate(blend.weight)),base.a);
}
