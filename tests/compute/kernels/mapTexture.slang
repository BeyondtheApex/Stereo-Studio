struct StudioParams {
    uint width;
    uint height;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
[[vk::binding(0, 0)]] [[vk::image_format("r32ui")]] Texture2DArray<uint> src;
[[vk::binding(1, 0)]] [[vk::image_format("r32ui")]] RWTexture2DArray<uint> dst;

[shader("compute")]
[numthreads(8,8,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=args.width||id.y>=args.height)return;
    uint i=(id.z*args.height+id.y)*args.width+id.x;
    dst[id]=src.Load(int4(id,0))*13u+9u;
}
