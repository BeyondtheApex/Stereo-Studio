[[vk::binding(0,0)]] StructuredBuffer<uint> seed;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> result;
[[vk::push_constant]] ConstantBuffer<uint4> params;

// The engine must validate the arbitrary buffer written by this kernel.
[shader("compute")]
[numthreads(1,1,1)]
void produceUnchecked() {
    uint scale=seed[0];
    result[0]=0;
    result[1]=params.x*scale;
    result[2]=params.y*scale;
    result[3]=params.z*scale;
}

[shader("compute")]
[numthreads(1,1,1)]
void markGroups(uint3 p:SV_DispatchThreadID) {
    if(p.x<8 && p.y<4 && p.z<4) {
        uint i=(p.z*4+p.y)*8+p.x;
        result[i]=0x78450000u+i+seed[0];
    }
}
