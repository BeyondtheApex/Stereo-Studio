// Shared by the independently linked DLLs and the public Slang control.
struct Params { uint strength; uint ordinal; uint reset; };
[[vk::push_constant]] ConstantBuffer<Params> effect;
// The D3D12 fixture gives each eye a descriptor for one array slice.
#ifndef STUDIO_ARRAY_VIEW
#define STUDIO_ARRAY_VIEW 0
#endif
#if STUDIO_ARRAY_VIEW
Texture2DArray<float4> source : register(t0);
#else
[[vk::binding(0,0)]] Texture2D<float4> source;
#endif
[[vk::binding(1,0)]] StructuredBuffer<uint> guide;
#if STUDIO_ARRAY_VIEW
RWTexture2DArray<float4> target : register(u0);
#else
[[vk::binding(2,0)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> target;
#endif
[[vk::binding(3,0)]] RWStructuredBuffer<uint> counters;
[[vk::binding(4,0)]] RWStructuredBuffer<uint> temporal;

[shader("compute")]
[numthreads(8,8,1)]
void filterImage(uint3 p: SV_DispatchThreadID){
    uint w,h;
#if STUDIO_ARRAY_VIEW
    uint layers;
    source.GetDimensions(w,h,layers);
#else
    source.GetDimensions(w,h);
#endif
    if(p.x>=w||p.y>=h)return;
    uint key=guide[0];
#if STUDIO_ARRAY_VIEW
    uint4 old=uint4(round(source.Load(int4(p.xy,0,0))*255));
#else
    uint4 old=uint4(round(source.Load(int3(p.xy,0))*255));
#endif
    uint3 add=uint3(key,effect.strength,effect.ordinal);
#if STUDIO_ARRAY_VIEW
    target[uint3(p.xy,0)]=
#else
    target[p.xy]=
#endif
        float4(float3((old.rgb+add)&255u)/255.0,1);
    if(p.x==0&&p.y==0){
        uint sum=key+(effect.reset!=0?0:temporal[0]);
        temporal[0]=sum;
        counters[0]=w*h;
        counters[1]=sum;
        counters[2]=effect.ordinal;
        counters[3]=key;
    }
}
