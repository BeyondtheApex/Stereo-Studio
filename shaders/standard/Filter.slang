// Small, independent fullscreen programs. Inputs can come from any graph.
struct Pixel {
    float4 screen:SV_Position;
    nointerpolation uint eye:TEXCOORD0;
};
[shader("vertex")]
Pixel fullscreen(uint index:SV_VulkanVertexID,uint eye:SV_ViewID) {
    Pixel v;
    v.screen=float4(index==1?3:-1,index==2?3:-1,.5,1.);
    v.eye=eye;
    return v;
}
[[vk::binding(0,0)]] Texture2DArray<float4> image;
[[vk::binding(1,0)]] Texture2DArray<float4> normals;
[[vk::binding(2,0)]] Texture2DArray<float> depth;
[[vk::binding(3,0)]] Texture2DArray<float4> motion;
[[vk::binding(4,0)]] Texture2DArray<float4> previous;
struct Settings { float weight; };
[[vk::push_constant]] ConstantBuffer<Settings> filterOptions;
int2 sizeOfImage() {
    uint width,height,layers;
    image.GetDimensions(width,height,layers);
    return int2(width,height);
}
[shader("fragment")]
float4 outline(Pixel i):SV_Target0 {
    int2 p=int2(i.screen.xy);
    int4 texel=int4(p,i.eye,0);
    float4 color=image.Load(texel);
    float3 n=normals.Load(texel).xyz;
    float z=depth.Load(texel);
    float mark=0.;
    int2 m=sizeOfImage()-1;
    [unroll]for(int k=0;k<4;k++){
        int2 d=k==0?int2(1,0):k==1?int2(-1,0):k==2?int2(0,1):int2(0,-1);
        int4 q=int4(clamp(p+d,0,m),i.eye,0);
        float edge=abs(depth.Load(q)-z);
        float3 delta=normals.Load(q).xyz-n;
        mark=max(mark,max(smoothstep(.003,.04,edge),saturate(dot(delta,delta))));
    }
    color.rgb*=1.-mark*filterOptions.weight;
    return color;
}

[shader("fragment")]
float4 temporal(Pixel i):SV_Target0 {
    int4 texel=int4(int2(i.screen.xy),i.eye,0);
    float4 color=image.Load(texel);
    float4 velocity=motion.Load(texel);
    int2 extent=sizeOfImage();
    int2 p=int2(floor(i.screen.xy-velocity.xy*float2(extent)));
    if(velocity.w<=0.||any(p<0)||any(p>=extent))return color;
    float4 old=previous.Load(int4(p,i.eye,0));
    return lerp(color,old,filterOptions.weight);
}
