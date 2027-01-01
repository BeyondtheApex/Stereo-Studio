// UVs are computed independently of the negotiated target extent. No
// screenshot, CPU copy or descriptor-indexing extension is needed.
struct PlaneRegion {
    float4 position:SV_Position;
    float2 uv:TEXCOORD0;
};
[shader("vertex")]
PlaneRegion planeTriangle(uint id:SV_VertexID){
    PlaneRegion v;
    v.uv=float2(id==1?2:0,id==2?2:0);
    v.position=float4(v.uv*2-1,0,1);
    return v;
}
struct Region {
    float4 position:SV_Position;
    float2 uv:TEXCOORD0;
    nointerpolation uint layer:TEXCOORD1;
};
[[vk::binding(0,0)]] StructuredBuffer<uint> order;
[shader("vertex")]
Region displayTriangle(uint id:SV_VertexID,uint eye:SV_ViewID){
    PlaneRegion base=planeTriangle(id);
    Region v;
    v.uv=base.uv;
    v.position=base.position;
    v.layer=order[eye];
    return v;
}
struct Encoding {uint transfer;float opacity;};
[[vk::push_constant]] ConstantBuffer<Encoding> color;
[[vk::binding(1,0)]] Texture2DArray<float4> layers;
[[vk::binding(2,0)]] Texture2D<float4> plane;
float4 convertColor(float4 c){
    float3 x=max(c.rgb,0.0);
    if(color.transfer==1)
        x=select(x<=0.0031308,x*12.92,1.055*pow(x,1.0/2.4)-0.055);
    if(color.transfer==2)
        x=select(x<=0.04045,x/12.92,pow((x+0.055)/1.055,2.4));
    return float4(x,c.a*color.opacity);
}
[shader("fragment")]
float4 displayLayer(Region v):SV_Target0{
    uint w,h,n;
    layers.GetDimensions(w,h,n);
    uint2 p=min(uint2(saturate(v.uv)*float2(w,h)),uint2(w-1,h-1));
    return convertColor(layers.Load(int4(p,v.layer,0)));
}
[shader("fragment")]
float4 displayPlane(PlaneRegion v):SV_Target0{
    uint w,h;
    plane.GetDimensions(w,h);
    uint2 p=min(uint2(saturate(v.uv)*float2(w,h)),uint2(w-1,h-1));
    return convertColor(plane.Load(int3(p,0)));
}
