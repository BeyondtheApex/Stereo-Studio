// Small optical spread from actual emissive surfaces. Opaque highlights,
// sunlit plaster and the sky do not enter the filter.
[[vk::binding(0)]] Texture2D<float3> sources;
[[vk::binding(1)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> mask;
[[vk::binding(2)]] Texture2D<float4> inputLight;
[[vk::binding(3)]] SamplerState linearClamp;
[[vk::binding(4)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> spread;
struct Axis { uint horizontal; };
[[vk::push_constant]] ConstantBuffer<Axis> axis;

[shader("compute")]
[numthreads(8,8,1)]
void collectLight(uint3 tid : SV_DispatchThreadID) {
    uint w,h;
    sources.GetDimensions(w,h);
    uint2 p=tid.xy*4;
    if(p.x>=w || p.y>=h) return;
    float3 sum=0;
    [unroll]for(uint y=0;y<4;++y) [unroll]for(uint x=0;x<4;++x) {
        float3 e=sources[min(p+uint2(x,y), uint2(w-1,h-1))];
        float peak=max(e.x,max(e.y,e.z));
        sum+=e/(peak+.26);
    }
    mask[tid.xy]=float4(sum*(1./16.),0);
}

[shader("compute")]
[numthreads(8,8,1)]
void diffuseLight(uint3 tid : SV_DispatchThreadID) {
    uint w,h;
    inputLight.GetDimensions(w,h);
    if(tid.x>=w || tid.y>=h) return;
    float2 size=float2(w,h);
    float2 uv=(tid.xy+.5)/size;
    float2 stepUV=(axis.horizontal!=0 ? float2(1,0) : float2(0,1)) * (h/270.)/size;
    float3 sum=inputLight[tid.xy].rgb;
    float weight=1;
    // A bilinear lookup represents a pair of adjacent Gaussian taps.
    [unroll]for(int i=1;i<=13;i+=2) {
        float a=exp(-.5*i*i/39.), b=exp(-.5*(i+1)*(i+1)/39.);
        float2 offset=stepUV*(i+b/(a+b));
        sum+=(a+b)*(inputLight.SampleLevel(linearClamp,uv+offset,0).rgb+
                    inputLight.SampleLevel(linearClamp,uv-offset,0).rgb);
        weight+=2*(a+b);
    }
    spread[tid.xy]=float4(sum/weight,0);
}
