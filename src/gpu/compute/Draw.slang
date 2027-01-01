[[vk::binding(0,0)]] StructuredBuffer<uint> values;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> checked;
[[vk::binding(2,0)]] StructuredBuffer<uint> safeCount;
struct Settings {
    uint4 bounds;
    uint4 batch;
};
[[vk::push_constant]] ConstantBuffer<Settings> params;

[shader("compute")]
[numthreads(1,1,1)]
void validateCount() {
    uint count=values[params.bounds.x];
    bool valid=count<=params.batch.x;
    checked[0]=valid?count:0u;
    checked[1]=valid?0u:1u;
}

void validate(uint tid,uint active) {
    // First word, vertex capacity, instance limit, index capacity.
    uint4 limit=params.bounds;
    bool indexed=limit.w!=0;
    uint capacity=indexed?limit.w:limit.y;
    for(uint id=tid;id<params.batch.x;id+=params.batch.w) {
        uint dst=6u*id;
        if(id>=active) {
            // Clear stale command and status words when the count shrinks.
            [unroll] for(uint i=0;i<6;++i)checked[dst+i]=0;
            continue;
        }
        uint begin=limit.x+id*params.batch.y;
        uint count=values[begin];
        uint instances=values[begin+1];
        uint first=values[begin+2];
        uint fourth=values[begin+3];
        uint firstInstance=values[begin+(indexed?4u:3u)];
        bool valid=first<=capacity && count<=capacity-first &&
                   firstInstance<=limit.z && instances<=limit.z-firstInstance &&
                   (params.batch.z!=0 || firstInstance==0);
        checked[dst]=valid?count:0u;
        checked[dst+1]=valid?instances:0u;
        checked[dst+2]=valid?first:0u;
        checked[dst+3]=valid?fourth:0u;
        checked[dst+4]=(valid&&indexed)?firstInstance:0u;
        checked[dst+5]=valid?0u:1u;
    }
}

[shader("compute")]
[numthreads(64,1,1)]
void validateDraw(uint3 tid:SV_DispatchThreadID) {
    validate(tid.x,params.batch.x);
}
[shader("compute")]
[numthreads(64,1,1)]
void validateDrawCounted(uint3 tid:SV_DispatchThreadID) {
    validate(tid.x,safeCount[0]);
}

groupshared uint activeCount;
[shader("compute")]
[numthreads(64,1,1)]
void validateIndices(uint3 tid:SV_DispatchThreadID,uint lane:SV_GroupIndex) {
    // One atomic read per workgroup lets an invalid group cancel the scan
    // without racing another group reading the same command's count.
    uint4 limit=params.bounds;
    for(uint id=tid.y;id<params.batch.x;id+=params.batch.y) {
        uint dst=6u*id;
        if(lane==0) {
            uint n;
            InterlockedOr(checked[dst],0u,n);
            activeCount=n;
        }
        GroupMemoryBarrierWithGroupSync();
        uint count=activeCount;
        uint first=limit.x+checked[dst+2];
        uint offset=checked[dst+3];
        for(uint i=tid.x;i<count;i+=limit.w) {
            uint index=values[first+i];
            bool valid=index<=limit.z;
            // Keep arithmetic unsigned, even for INT_MIN.
            if(offset<0x80000000u) {
                valid=valid && offset<limit.y && index<limit.y-offset;
            } else {
                uint magnitude=0u-offset;
                valid=valid && index>=magnitude && index-magnitude<limit.y;
            }
            if(!valid) {
                uint previous;
                InterlockedExchange(checked[dst],0u,previous);
                InterlockedExchange(checked[dst+1],0u,previous);
                InterlockedOr(checked[dst+5],2u,previous);
                break;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
}
