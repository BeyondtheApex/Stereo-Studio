#pragma once
#include "Device.hpp"
#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>
#include <vector>

namespace studio::gpu {
// Sequential batches may use room up to the largest source already
// admitted by this load. Never grow the cap just to admit another group.
struct StagingBudget {
    VkDeviceSize minimum=4*1024*1024;
    VkDeviceSize largest{},peakBytes{},peakAllocated{};
    VkDeviceSize limit()const noexcept{return std::max(minimum,largest);}
};

// Cold uploads and reloads only. The caller builds a private asset generation
// and may publish it after flush(). The submission owns both ends of each
// transfer, including if the caller discards an unsuccessful generation.
template<class Target,auto Record>
class UploadBatch {
    struct Transfer {
        Buffer staging;
        std::shared_ptr<Target> target;
    };
    Device& device;
    std::vector<Transfer> pending;
    VkDeviceSize staged{},allocated{};
    StagingBudget& budget;
    bool failed{};
public:
    // A new high-water mark always occupies one submission on its own.
    static constexpr size_t maxEntries=64;
    VkDeviceSize bytes{};
    size_t copies{},submits{};
    double queueMs{};

    UploadBatch(Device& d,StagingBudget& staging):device(d),budget(staging){}
    [[nodiscard]] std::shared_ptr<Target> stage(Target target,VkDeviceSize size,auto&& fill){
        ensure(!failed,"Abandoned asset batch");
        ensure(size,"Empty upload");
        const auto limit=budget.limit();
        if(!pending.empty()&&(pending.size()==maxEntries||size>limit||staged>limit-size))flush();
        auto host=device.staging(size);
        fill(host);
        auto result=std::make_shared<Target>(std::move(target));
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(host.allocator,host.allocation,&info);
        pending.push_back({std::move(host),result});
        staged+=size;allocated+=info.size;
        bytes+=size;++copies;
        budget.largest=std::max(budget.largest,size);
        budget.peakBytes=std::max(budget.peakBytes,staged);
        budget.peakAllocated=std::max(budget.peakAllocated,allocated);
        return result;
    }
    void flush(uint64_t timeout=UINT64_MAX){
        ensure(!failed,"Abandoned asset batch");
        if(pending.empty())return;
        using Clock=std::chrono::steady_clock;
        const auto start=Clock::now();
        failed=true;
        device.immediateFor(timeout,[&](VkCommandBuffer cmd){
            for(const auto& item:pending)Record(cmd,item.staging,*item.target);
        },pending);
        queueMs+=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        pending.clear();
        staged=allocated=0;
        ++submits;failed=false;
    }
};
} // namespace studio::gpu
