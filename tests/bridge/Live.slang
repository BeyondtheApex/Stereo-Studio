#include "../../shaders/solver.slangh"
[[vk::binding(0,0)]] ByteAddressBuffer poses;
[[vk::binding(1,0)]] StructuredBuffer<float4> tiles;
struct Tile {
    float4 p:SV_Position;
    nointerpolation float3 radiance:TEXCOORD0;
};
float2 corner(uint v){
    return float2((v==1||v==2||v==4)?1:0,(v==2||v==4||v==5)?1:0);
}
[shader("vertex")]
Tile panel(uint id:SV_VertexID,uint instance:SV_InstanceID,uint eye:SV_ViewID){
    Tile v;
    float4 data=tiles[instance];
    SolverPose hand=solverHand(poses);
    float level=clamp(.7+.5*hand.position.x,.05,.95);
    v.p=float4((data.xy+corner(id))/32.-1.,.25+.25*data.w,1.);
    v.radiance=float3(eye==0?level:.125,eye==1?level:.125,.125+.5*data.z);
    return v;
}
[shader("fragment")]
float4 paint(Tile v):SV_Target0{
    return float4(v.radiance,1);
}

struct Board {
    float4 p:SV_Position;
    float2 uv:TEXCOORD0;
};
[[vk::binding(2,0)]] Texture2D<float4> card;
[[vk::binding(3,0)]] SamplerState edge;
[shader("vertex")]
Board panelObject(uint id:SV_VertexID){
    Board v;
    v.uv=corner(id);
    float z=.9+.3*v.uv.x;
    v.p=float4(.14+.58*v.uv.x,(v.uv.y-.5)*.8,.25,z);
    return v;
}
[shader("fragment")]
float4 panelImage(Board v):SV_Target0{
    return float4(card.SampleLevel(edge,v.uv,0).xyz,1);
}

[shader("vertex")]
float4 fullscreen(uint id:SV_VertexID):SV_Position{
    return float4(id==1?3:-1,id==2?3:-1,0,1);
}
[shader("fragment")]
float4 black():SV_Target0{return float4(0,0,0,1);}
[[vk::binding(4,0)]] Texture2DArray<float4> shot;
[[vk::binding(5,0)]] Texture2DArray<float4> history;
[shader("fragment")]
float4 expose(float4 position:SV_Position,uint eye:SV_ViewID):SV_Target0{
    int2 pixel=int2(position.xy);
    float4 accum=history.Load(int4(pixel,eye,0));
    // Discard the preceding exposure after its two half-weight taps.
    bool second=accum.w==.5;
    int2 point=pixel*6+(second?4:1);
    return (second?accum:0)+.5*shot.Load(int4(point,eye,0));
}
