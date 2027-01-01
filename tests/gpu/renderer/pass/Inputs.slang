[[vk::binding(0)]] Texture2D<float4> color;
[[vk::binding(1)]] Texture2D<float4> mip;
[[vk::binding(2)]] TextureCube<float4> sky;
[[vk::binding(3)]] Texture3D<float4> volume;
[[vk::binding(4)]] Texture2D<float> z;
[[vk::binding(5)]] SamplerState nearest;
[[vk::binding(6)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> packed;
[shader("compute")]
[numthreads(8,8,1)]
void flatten(uint3 p:SV_DispatchThreadID){
    float face=sky.SampleLevel(nearest,float3(0,0,-1),0).r;
    packed[p.xy]=float4(color.Load(int3(p.xy,0)).r+face,
        mip.Load(int3(p.xy,0)).g+volume.Load(int4(p.xy,1,0)).r,
        z.Load(int3(p.xy,0))*(128.0/255.0),1);
}
