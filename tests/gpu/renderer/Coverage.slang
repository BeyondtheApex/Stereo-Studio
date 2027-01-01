struct Triangle {
    float4 position:SV_Position;
    nointerpolation uint eye:TEXCOORD0;
};
[shader("vertex")]
Triangle sampleTriangle(uint id:SV_VertexID,uint eye:SV_ViewID){
    Triangle v;
    v.position=float4(id==1?-1:1,id==2?-1:1,.25+.25*eye,1);
    v.eye=eye;
    return v;
}
struct Pixel {
    float4 color:SV_Target0;
    uint id:SV_Target1;
};
[shader("fragment")]
Pixel cover(Triangle v){
    Pixel out;
    out.color=float4(v.eye==0?1:0,v.eye==1?1:0,0,1);
    out.id=117+v.eye;
    return out;
}

[[vk::binding(0,0)]] Texture2D<float4> texture;
[shader("fragment")]
float4 level(float4 position:SV_Position):SV_Target0{
    return texture.Load(int3(0,0,int(position.x)));
}
