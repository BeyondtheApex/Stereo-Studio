struct Vertex {
    [[vk::location(0)]] float2 pos:POSITION;
    [[vk::location(1)]] uint code:COLOR0;
    [[vk::location(2)]] int sign:COLOR1;
    [[vk::location(3)]] float4 tint:COLOR2;
};
struct Output {
    float4 position:SV_Position;
    float4 color:COLOR0;
};
[shader("vertex")]
Output streamVertex(Vertex input){
    Output result;
    result.position=float4(input.pos,0,1);
    result.color=input.code==42&&input.sign<0?input.tint:0;
    return result;
}
[shader("fragment")]
float4 streamPixel(Output v):SV_Target0 { return v.color; }
