#include "PxVulkanContacts.slangh"

[[vk::binding(0, 0)]] ByteAddressBuffer contacts;
[[vk::binding(1, 0)]] RWByteAddressBuffer result;
struct Actors {
    uint2 hand;
    uint2 prop;
    uint2 table;
    uint capacity;
    uint generation;
};
[[vk::push_constant]] ConstantBuffer<Actors> actors;

bool matchPair(PxVk::ContactPair p, uint2 a, uint2 b)
{
    return (all(p.actor0 == a) && all(p.actor1 == b)) ||
           (all(p.actor1 == a) && all(p.actor0 == b));
}

bool inside(uint start, uint items, uint stride, uint bytes)
{
    return (start & 3) == 0 && start <= bytes && items <= (bytes - start) / stride;
}

static const uint malformed = 1u << 30;
struct Summary {
    uint status,decoded,flags,first;
    float tableImpulse,propImpulse,strongest;
    float3 handImpulse;
    uint2 counterpart;
};
groupshared Summary partials[64];

Summary summarize(uint start,uint stride,uint pairs,uint total)
{
    Summary s=(Summary)0;
    s.strongest=-1;
    for (uint i=start; s.status==0 && i<pairs; i+=stride) {
        let p = PxVk::pairAt(contacts, 0, i);
        s.decoded++;
        bool ht = matchPair(p, actors.hand, actors.table);
        bool hp = matchPair(p, actors.hand, actors.prop);
        bool pt = matchPair(p, actors.prop, actors.table);
        bool hand0 = all(p.actor0 == actors.hand);
        bool hand1 = all(p.actor1 == actors.hand);
        if (!pt && !hand0 && !hand1) continue;
        if ((p.pointStride != 16 && p.pointStride != 32) ||
            !inside(p.patches, p.patchCount, 64, total) ||
            !inside(p.points, p.count, p.pointStride, total) ||
            !inside(p.forces, p.count, 4, total)) {
            s.status = malformed;
            break;
        }
        float impulse = 0;
        float3 reaction = 0;
        bool touching = false;
        for (uint patch = 0; s.status == 0 && patch < p.patchCount; ++patch) {
            let h = PxVk::patchAt(contacts, p, patch);
            if (h.first > p.count || h.count > p.count-h.first || !all(isfinite(h.normal))) {
                s.status = malformed;
                break;
            }
            float magnitude = 0;
            for (uint j = h.first; j < h.first+h.count; ++j) {
                float sep = asfloat(contacts.Load(p.points + j*p.pointStride + 12));
                float load = asfloat(contacts.Load(p.forces + j*4));
                if (!isfinite(sep) || !isfinite(load)) {s.status = malformed; break;}
                touching |= sep <= 0.001 || load > 0.00001;
                magnitude += max(load, 0.0);
            }
            impulse += magnitude;
            reaction += magnitude*h.normal;
        }
        if (!touching) continue;
        if (ht) {s.flags |= 1; s.tableImpulse += impulse;}
        if (pt) s.flags |= 2;
        if (hp) {s.flags |= 4; s.propImpulse += impulse;}
        if (hand0 || hand1) {
            s.handImpulse += hand0 ? reaction : -reaction;
            if (!ht && impulse > s.strongest) {
                s.first = i;
                s.strongest = impulse;
                s.counterpart = hand0 ? p.actor1 : p.actor0;
            }
        }
    }
    return s;
}

void publish(uint3 header,Summary s)
{
    result.Store4(0, uint4(s.status, header.y, header.z, s.decoded));
    result.Store4(16, uint4(s.flags, asuint(s.tableImpulse), asuint(s.propImpulse), actors.generation));
    result.Store4(32, asuint(float4(s.handImpulse, s.strongest)));
    result.Store4(48, uint4(s.counterpart, 0, 0));
}

// A rejected Direct copy can consist solely of a header. Do not touch
// variable-length data on this path. Small scenes need no reduction.
[shader("compute")]
[numthreads(64,1,1)]
void contactSummary(uint lane : SV_GroupIndex)
{
    uint3 header = PxVk::header(contacts, 0);
    if (header.x!=0 || header.z>actors.capacity || !inside(16, header.y, 64, header.z)) {
        if (lane==0) {
            Summary failure=(Summary)0;
            failure.status=header.x!=0 ? header.x : malformed;
            publish(header,failure);
        }
        return;
    }
    if (header.y<=8) {
        if (lane==0) publish(header,summarize(0,1,header.y,header.z));
        return;
    }
    partials[lane]=summarize(lane,64,header.y,header.z);
    // One workgroup keeps the output compact and avoids global atomics.
    [unroll]
    for (uint step=32;step!=0;step>>=1) {
        GroupMemoryBarrierWithGroupSync();
        if (lane<step) {
            Summary a=partials[lane];
            Summary b=partials[lane+step];
            a.status|=b.status;
            a.flags|=b.flags;
            a.decoded+=b.decoded;
            a.tableImpulse+=b.tableImpulse;
            a.propImpulse+=b.propImpulse;
            a.handImpulse+=b.handImpulse;
            if (b.strongest>a.strongest || (b.strongest==a.strongest && b.first<a.first)) {
                a.strongest=b.strongest;
                a.first=b.first;
                a.counterpart=b.counterpart;
            }
            partials[lane]=a;
        }
    }
    if (lane==0) publish(header,partials[0]);
}
