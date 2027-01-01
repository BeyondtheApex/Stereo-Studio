struct Vertex {
    float4 pos:SV_Position;
    nointerpolation uint lane:TEXCOORD0;
};
struct Lane {uint offset;};
[[vk::push_constant]] ConstantBuffer<Lane> route;
[shader("vertex")]
Vertex layerVertex(uint id:SV_VertexID,uint layer:SV_ViewID){
    Vertex v;
    v.pos=float4(id==1?3:-1,id==2?3:-1,0,1);
    v.lane=layer+route.offset;
    return v;
}
[shader("fragment")]
float4 layerColor(Vertex v):SV_Target0{
    return float4(v.lane==0?1:0,v.lane==1?1:0,v.lane==2?1:0,1);
}
