[[vk::binding(11)]] [[vk::image_format("r32f")]] RWTexture3D<float> cells;
[shader("compute")]
[numthreads(1,1,1)]
void stamp(uint3 id:SV_DispatchThreadID){
    cells[id]=float(4*id.z+2*id.y+id.x);
}

[[vk::binding(0)]] TextureCube<float> sky;
[[vk::binding(1)]] TextureCubeArray<float> probes;
[[vk::binding(2)]] Texture2D<float> face;
[[vk::binding(3)]] Texture3D<float> volume;
[[vk::binding(4)]] Texture3D<float> stamped;
[[vk::binding(5)]] Texture2D<float> shadow;
[[vk::binding(6)]] SamplerState point;
[[vk::binding(7)]] SamplerState edge;
[[vk::binding(8)]] SamplerState lod;
[[vk::binding(9)]] SamplerComparisonState compareDepth;
[[vk::binding(10)]] RWStructuredBuffer<float4> samples;

[shader("compute")]
[numthreads(1,1,1)]
void inspect(){
    const float3 directions[6]={
        float3(1,0,0),float3(-1,0,0),float3(0,1,0),
        float3(0,-1,0),float3(0,0,1),float3(0,0,-1)
    };
    [unroll] for(uint i=0;i<6;i++){
        float3 d=directions[i];
        samples[i]=float4(sky.SampleLevel(point,d,0),probes.SampleLevel(point,float4(d,0),1),
            probes.SampleLevel(point,float4(d,1),2),sky.SampleLevel(point,d,1));
    }
    // The seam between +X and +Z is exactly halfway between two face centers.
    samples[6]=float4(sky.SampleLevel(edge,float3(1,0,1),0),face.Load(int3(0,0,0)),
        volume.Load(int4(0,0,1,0)),volume.SampleLevel(lod,float3(.25,.25,.25),0));
    samples[7]=float4(stamped.Load(int4(0,0,1,0)),stamped.Load(int4(1,1,0,0)),
        shadow.SampleCmpLevelZero(compareDepth,float2(.5,.5),.25),
        shadow.SampleCmpLevelZero(compareDepth,float2(.5,.5),.75));
    samples[8]=float4(stamped.SampleLevel(point,float3(1.25,.25,.25),0),
        stamped.SampleLevel(point,float3(.25,1.25,.25),0),
        stamped.SampleLevel(point,float3(.75,.75,1.25),0),
        sky.SampleLevel(edge,float3(0,1,0),.5));
}
