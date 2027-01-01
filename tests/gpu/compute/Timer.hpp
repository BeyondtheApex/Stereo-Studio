#pragma once
#include "gpu/Device.hpp"
#include "gpu/graph/Graph.hpp"

namespace studio::gpu::test {
struct Timer {
    Device& vk;
    VkQueryPool pool{};
    explicit Timer(Device& d):vk(d){
        if(!vk.timestampBits)return;
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType=VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount=2;
        STUDIO_VK(vkCreateQueryPool(vk.dev,&info,nullptr,&pool));
    }
    Timer(const Timer&)=delete;
    Timer& operator=(const Timer&)=delete;
    ~Timer(){if(pool)vkDestroyQueryPool(vk.dev,pool,nullptr);}
    void stamp(Graph& g,bool end)const{
        if(pool)g.cut(end?"After GPU stage":"Before GPU stage",[this,end](VkCommandBuffer cmd){
            if(!end)vkCmdResetQueryPool(cmd,pool,0,2);
            vkCmdWriteTimestamp2(cmd,VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,pool,std::uint32_t(end));
        });
    }
    double readUs()const{
        if(!pool)return -1;
        std::uint64_t ticks[2]{};
        STUDIO_VK(vkGetQueryPoolResults(vk.dev,pool,0,2,sizeof(ticks),ticks,sizeof(ticks[0]),VK_QUERY_RESULT_64_BIT));
        auto mask=UINT64_MAX>>(64-vk.timestampBits);
        return ((ticks[1]-ticks[0])&mask)*double(vk.props.limits.timestampPeriod)*1e-3;
    }
};

} // namespace studio::gpu::test
