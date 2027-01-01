#pragma once
#include "core/Check.hpp"
#include <vulkan/vulkan.h>
#include <algorithm>
#include <bit>
#include <cstdint>
#include <functional>
#include <span>

namespace studio::gpu {
// Multiview timestamps can occupy a query per view. On some drivers even a
// write immediately after ending rendering marks adjacent queries available
// with zero values. Isolate logical sites (including consecutive frame slots)
// without changing their stages or requiring extra timestamp commands.
class TimestampLayout {
    uint32_t stride_=1;
public:
    void includeMask(uint32_t mask)noexcept{
        // Also cover sparse view indices. A zero mask keeps the scalar path.
        stride_=std::max(stride_,uint32_t(std::bit_width(mask)));
    }
    uint32_t queries(uint32_t count)const{
        ensure(count<=UINT32_MAX/stride_,"Timestamp query range overflow");
        return count*stride_;
    }
    size_t scratch(uint32_t count)const noexcept{
        return stride_==1?0:count;
    }
    void reset(VkCommandBuffer cmd,VkQueryPool pool,uint32_t first,uint32_t count)const{
        ensure(count&&uint64_t(first)+count<=UINT32_MAX/stride_,
               "Invalid timestamp reset interval");
        vkCmdResetQueryPool(cmd,pool,queries(first),queries(count));
    }
    void stamp(VkCommandBuffer cmd,VkQueryPool pool,uint32_t index,VkPipelineStageFlags2 stage)const{
        vkCmdWriteTimestamp2(cmd,stage,pool,queries(index));
    }
    // Call after the owning submission retires. Unwritten padding may be
    // unavailable forever. Never wait for it and never expose its values.
    VkResult read(VkDevice device,VkQueryPool pool,uint32_t first,std::span<uint64_t> ticks,
                  std::span<uint64_t> storage)const{
        ensure(!ticks.empty()&&ticks.size()<=UINT32_MAX/stride_&&
               first<=UINT32_MAX/stride_-ticks.size(),"Invalid timestamp read interval");
        const auto count=uint32_t(ticks.size());
        if(stride_==1)return vkGetQueryPoolResults(device,pool,first,count,ticks.size_bytes(),
            ticks.data(),sizeof(uint64_t),VK_QUERY_RESULT_64_BIT);
        ensure(storage.size()>=scratch(count),"Insufficient timestamp scratch space");
        // Skip every physical hole, including the trailing padding of the last
        // site. A bulk query would ask the driver for availability at every
        // unused index. Keep the previous pair intact on a partially ready read.
        const std::less<const uint64_t*> less;
        ensure(!less(ticks.data(),storage.data()+count)||!less(storage.data(),ticks.data()+count),
               "Timestamp scratch overlaps output");
        uint32_t physical=queries(first);
        for(uint32_t i=0;i<count;++i,physical+=stride_){
            const auto status=vkGetQueryPoolResults(device,pool,physical,1,sizeof(uint64_t),
                &storage[i],sizeof(uint64_t),VK_QUERY_RESULT_64_BIT);
            if(status!=VK_SUCCESS)return status;
        }
        std::copy_n(storage.data(),count,ticks.data());
        return VK_SUCCESS;
    }
};
}
