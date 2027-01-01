// Explicit storage formats keep the shader signature independent of host
// texture packing. Use binary fractions or extrema for unambiguous readback.
[[vk::binding(0)]] [[vk::image_format("rg16f")]] RWTexture2D<float2> motion;
[[vk::binding(1)]] [[vk::image_format("r16f")]] RWTexture2D<float> luminance;
[[vk::binding(2)]] [[vk::image_format("r32f")]] RWTexture2D<float> distance;
[[vk::binding(3)]] [[vk::image_format("r8")]] RWTexture2D<float> mask;
[[vk::binding(4)]] [[vk::image_format("rg8")]] RWTexture2D<float2> edges;
[[vk::binding(5)]] Texture2D<float> coverage;
[[vk::binding(6)]] Texture2D<float2> classes;

[shader("compute")]
[numthreads(1,1,1)]
void fields(uint3 id:SV_DispatchThreadID){
    uint2 p=id.xy;
    motion[p]=float2(-.25,.5);
    luminance[p]=.125;
    distance[p]=float(p.x+3*p.y);
    mask[p]=coverage.Load(int3(p,0));
    edges[p]=classes.Load(int3(p,0));
}

[shader("fragment")]
float3 radiance():SV_Target{return float3(1,2,.5);}

[[vk::binding(7)]] Texture2D<float4> unsignedPair;
[[vk::binding(8)]] Texture2D<float4> signedPair;
[[vk::binding(9)]] Texture2D<float4> unsignedHDR;
[[vk::binding(10)]] Texture2D<float4> signedHDR;
[[vk::binding(11)]] Texture2D<float4> normalized;
[[vk::binding(12)]] Texture2D<float4> encoded;
[[vk::binding(13)]] SamplerState smooth;
[[vk::binding(14)]] RWStructuredBuffer<float4> observed;

[shader("compute")]
[numthreads(1,1,1)]
void decodeBlocks(uint3 id:SV_DispatchThreadID){
    int3 p=int3(id.xy,0);
    uint i=3*(id.x+7*id.y);
    observed[i]=float4(unsignedPair.Load(p).xy,signedPair.Load(p).xy);
    observed[i+1]=float4(unsignedHDR.Load(p).xy,signedHDR.Load(p).xy);
    float2 uv=(float2(id.xy)+.5)/float2(7,5);
    observed[i+2]=float4(normalized.SampleLevel(smooth,uv,0).rg,encoded.SampleLevel(smooth,uv,0).ra);
}

[[vk::binding(15)]] Texture2DArray<float4> chain;
[shader("compute")]
[numthreads(1,1,1)]
void decodeLevels(uint3 id:SV_DispatchThreadID){
    observed[id.x+3*id.y]=chain.Load(int4(0,0,id.y,id.x));
}

// The same two immutable modules run for full and packed motion. The second
// pass consumes only motion.xy, never the default values of omitted channels.
[shader("fragment")]
float4 velocity(float4 p:SV_Position,uint eye:SV_ViewID):SV_Target{
    float2 v=(float2(p.xy)-float2(960,540))/float2(967,557);
    return float4(v*float2(eye==0?-.75:.75,.625),0,0);
}
[[vk::binding(16)]] Texture2DArray<float4> vectors;
[shader("fragment")]
float resolve(float4 p:SV_Position,uint eye:SV_ViewID):SV_Target{
    float2 v=vectors.Load(int4(uint2(p.xy),eye,0)).xy;
    return dot(v,v);
}
