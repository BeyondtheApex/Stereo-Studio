struct Interpolant {
    float4 position : SV_Position;
    nointerpolation float red : TEXCOORD0;
};
#if defined(FIXED)
[[vk::binding(5)]] Texture2D<float4> pages[2];
#else
[[vk::binding(5)]] Texture2D<float4> pages[];
#endif
[[vk::binding(6)]] Texture2D<float4> higher;

[shader("vertex")]
Interpolant span(uint id : SV_VertexID) {
    Interpolant o;
    o.position=float4(id==1?3:-1,id==2?3:-1,0,1);
    o.red=pages[NonUniformResourceIndex(id/3)].Load(int3(0,0,0)).r;
    return o;
}
[shader("fragment")]
float4 combine(Interpolant input):SV_Target0 {
    uint i=uint(input.position.x)+1;
    return float4(input.red,pages[NonUniformResourceIndex(i)].Load(int3(0,0,0)).r,0,1);
}
[shader("fragment")]
float4 higherBinding(Interpolant input):SV_Target0 {
    return float4(input.red,higher.Load(int3(0,0,0)).r,0,1);
}
