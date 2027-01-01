struct StudioParams {
    uint count;
    uint width;
    uint height;
};
[[vk::push_constant]] ConstantBuffer<StudioParams> args;
[[vk::binding(0, 0)]] StructuredBuffer<uint> source;
[[vk::binding(1, 0)]] [[vk::image_format("r32ui")]] Texture2DArray<uint> tex;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> dst;

[shader("compute")]
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
#include "elementGuard.slangh"
    uint i=id.x;
    uint j=args.count-1u-i;
    uint x=j%args.width, y=(j/args.width)%args.height, z=j/(args.width*args.height);
    dst[i]=source[i]+3u*tex.Load(int4(x,y,z,0));

}
