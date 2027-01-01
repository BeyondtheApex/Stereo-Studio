[[vk::binding(0, 0)]] [[vk::image_format("r32ui")]] RWTexture2D<uint> changed;

[shader("compute")]
[numthreads(4,4,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=9||id.y>=5)return;
    changed[id.xy]=changed[id.xy]+7u;
}
