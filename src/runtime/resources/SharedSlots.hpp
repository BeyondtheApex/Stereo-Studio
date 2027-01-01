#pragma once
#include "contracts/generated/Native.h"
#include "native/Shared.h"
#include <vector>

namespace studio::resources {

// One entry per imported allocation. Owned by the catalog across world
// replacement. The owner reads/offers at the ECS boundary. A serialized
// submission task resolves a borrow before the next owner boundary.
// No driver calls, callback into a producer or ledger for host-only rows.
class SharedSlots final {
    std::vector<StudioSharedReceipt> slots;

    static uint64_t point(const StudioSharedReceipt& r)noexcept{
        return (uint64_t(r.ready[1])<<32)|r.ready[0];
    }
    void resolve(StudioSharedSlice sample,StudioSharedState result)noexcept{
        if(!sample.ready||sample.slot>=slots.size())return;
        auto& r=slots[sample.slot];
        if(r.state==STUDIO_SHARED_STATE_OFFERED&&point(r)==sample.ready)r.state=result;
    }
public:
    explicit SharedSlots(uint32_t n):slots(n){}
    uint32_t size()const noexcept{return uint32_t(slots.size());}
    const StudioSharedReceipt* data()const noexcept{return slots.data();}

    // An outstanding offer may only be replaced by a different allocation
    // or explicitly cleared. Reusing it before a decision loses the lease.
    bool accepts(StudioSharedSlice sample)const noexcept{
        if(sample.slot>=slots.size())return false;
        const auto& r=slots[sample.slot];
        return r.state!=STUDIO_SHARED_STATE_OFFERED&&sample.ready>point(r);
    }
    void offer(StudioSharedSlice sample)noexcept{
        slots[sample.slot]={{uint32_t(sample.ready),uint32_t(sample.ready>>32)},STUDIO_SHARED_STATE_OFFERED};
    }
    bool offered(StudioSharedSlice sample)const noexcept{
        if(sample.slot>=slots.size())return false;
        const auto& r=slots[sample.slot];
        return r.state==STUDIO_SHARED_STATE_OFFERED&&sample.ready==point(r);
    }
    void discard(StudioSharedSlice sample)noexcept{resolve(sample,STUDIO_SHARED_STATE_DISCARDED);}
    void submitted(StudioSharedSlice sample)noexcept{resolve(sample,STUDIO_SHARED_STATE_SUBMITTED);}
};

} // namespace studio::resources
