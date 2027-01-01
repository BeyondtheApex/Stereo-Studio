// The host supplies synchronized view observations, in application order.
[[vk::binding(0,0)]] StructuredBuffer<float4> observations;
struct Live {
    float4 position:SV_Position;
    nointerpolation float4 color:TEXCOORD0;
};
[shader("vertex")]
Live predictedEye(uint vertex:SV_VertexID,uint eye:SV_ViewID){
    Live v;
    v.position=float4(vertex==1?3:-1,vertex==2?3:-1,0,1);
    float4 p=observations[eye];
    v.color=float4(saturate(.5+p.x),saturate(.5+p.y*.1),saturate(p.z*.25+p.w),1);
    return v;
}
[shader("fragment")]
float4 observeEye(Live v):SV_Target0{return v.color;}
