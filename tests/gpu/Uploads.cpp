// Bound the staging footprint, and hold both ends of every pending copy
// across a real graphics queue deadline.
#include "TestFrame.hpp"
#include "QueueGate.hpp"
#include "gpu/UploadBatch.hpp"
#include "gpu/graph/Commands.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::test;

void copy(VkCommandBuffer cmd,const Buffer& source,Buffer& dest){
    VkBufferCopy op{0,0,source.bytes};
    vkCmdCopyBuffer(cmd,source.handle,dest.handle,1,&op);
    VkMemoryBarrier2 release{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    release.srcStageMask=VK_PIPELINE_STAGE_2_COPY_BIT;
    release.srcAccessMask=VK_ACCESS_2_TRANSFER_WRITE_BIT;
    release.dstStageMask=VK_PIPELINE_STAGE_2_HOST_BIT;
    release.dstAccessMask=VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    info.memoryBarrierCount=1;info.pMemoryBarriers=&release;
    vkCmdPipelineBarrier2(cmd,&info);
}
using Batch=UploadBatch<Buffer,copy>;

auto add(Device& d,Batch& batch,size_t bytes,unsigned char value){
    return batch.stage(d.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true),bytes,[&](Buffer& host){
        std::array<unsigned char,64> data;
        ensure(bytes<=data.size(),"Unexpected upload test size");
        data.fill(value);
        host.write(data.data(),bytes);
    });
}

void verify(Buffer& result,unsigned char expected){
    result.invalidate();
    auto ptr=static_cast<unsigned char*>(result.mapped);
    ensure(std::all_of(ptr,ptr+result.bytes,[=](auto c){return c==expected;}),"Staged contents changed");
}

void grouping(Device& d){
    const auto start=d.latest();
    StagingBudget staging{32};
    Batch batch(d,staging);
    batch.flush();
    auto a=add(d,batch,16,0x11);
    auto b=add(d,batch,16,0x22);
    ensure(d.latest()==start,"Exact fit was flushed early");
    auto c=add(d,batch,48,0x33);
    ensure(d.latest()==start+1&&staging.peakBytes==48,"Oversized source held earlier staging");
    verify(*a,0x11);verify(*b,0x22);
    auto e=add(d,batch,4,0x44);
    verify(*c,0x33);
    batch.flush();batch.flush();
    verify(*e,0x44);
    ensure(d.latest()==start+3&&batch.bytes==84&&batch.submits==3&&batch.copies==4&&
           staging.peakAllocated>=staging.peakBytes&&staging.largest==48,"Upload batch accounting changed");

    Batch reuse(d,staging);
    auto f=add(d,reuse,24,0x51);
    auto g=add(d,reuse,24,0x52);
    reuse.flush();
    verify(*f,0x51);verify(*g,0x52);
    ensure(reuse.submits==1&&staging.peakBytes==48&&staging.limit()==48,
           "A prior single allocation did not bound the next batch");
    StagingBudget small;
    Batch tiny(d,small);
    for(size_t i=0;i<=Batch::maxEntries;++i)add(d,tiny,4,0x55);
    tiny.flush();
    ensure(tiny.submits==2&&small.peakBytes==4*Batch::maxEntries,"Unbounded small uploads");
    auto before=d.latest();
    std::weak_ptr<Buffer> canceled;
    {
        Batch candidate(d,small);
        canceled=add(d,candidate,4,0x66);
        rejects([&]{
            (void)candidate.stage(d.buffer(4,VK_BUFFER_USAGE_TRANSFER_DST_BIT),4,
                                  [](Buffer&){throw std::invalid_argument("fill failed");});
        },"Failed staging was accepted");
    }
    ensure(canceled.expired()&&d.latest()==before,"Discarded generation submitted GPU work");
}

void transient(Device& d){
    // Count the actual VMA blocks on both sides of the submission. The
    // destination remains live, so only the transfer source may disappear.
    constexpr VkDeviceSize size=33u<<20;
    auto result=d.buffer(size,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
    auto statistics=[&]{
        VmaTotalStatistics totals{};
        vmaCalculateStatistics(d.allocator,&totals);
        return totals.total.statistics;
    };
    const auto before=statistics();
    StagingBudget budget;
    Batch batch(d,budget);
    auto submitted=batch.stage(std::move(result),size,[](Buffer& host){
        std::memset(host.mapped,0x5c,size_t(host.bytes));
        STUDIO_VK(vmaFlushAllocation(host.allocator,host.allocation,0,host.bytes));
    });
    const auto live=statistics();
    ensure(live.blockCount==before.blockCount+1&&live.allocationCount==before.allocationCount+1&&
           live.blockBytes-before.blockBytes==live.allocationBytes-before.allocationBytes&&
           live.blockBytes>=before.blockBytes+size,"Large staging grew a pooled block");
    batch.flush();
    const auto retired=statistics();
    ensure(retired.blockCount==before.blockCount&&retired.blockBytes==before.blockBytes&&
           retired.allocationCount==before.allocationCount&&retired.allocationBytes==before.allocationBytes,
           "Large staging survived retirement");
    verify(*submitted,0x5c);
}

void commands(Device& d){
    rejects([&]{Commands invalid(d,d.graphQueue(),0);},"Accepted zero command slots");
    rejects([&]{Commands invalid(d,{},1);},"Accepted absent command owner");
    Commands owner(d,d.graphQueue(),2);
    rejects([&]{owner.commit("empty");},"Submitted an unopened graph");
    ensure(owner.begin(0),"No initial command slot");
    rejects([&]{owner.begin(1);},"Concurrent recording on a single graph");
    rejects([&]{owner.retire(0);},"Retired an active command slot");
    auto start=d.latest();
    owner.graph().cut("discarded",[](VkCommandBuffer){throw std::invalid_argument("recording");});
    rejects([&]{owner.commit("discarded");},"Recording failure committed");
    owner.cancel();
    ensure(!owner.pending(0)&&d.latest()==start,"Cancelled graph reached queue");
    QueueGate gate(d);
    gate.hold();
    for(uint32_t i=0;i<2;++i){
        ensure(owner.begin(i),"No free command slot");
        owner.graph().cut("probe",[](VkCommandBuffer){});
        auto point=owner.commit("ring-probe");
        ensure(point==owner.pending(i)&&point==owner.graph().completion()&&point.value==start+i+1,
               "Lost recording completion");
        rejects([&]{owner.cancel();},"Cancelled an accepted submission");
        ensure(!owner.retire(i)&&!owner.begin(i),"Reused pending command storage");
    }
    gate.afterSubmit();
    gate.release();
    STUDIO_VK(d.wait(owner.pending(1),10'000'000'000ull));
    for(uint32_t i=0;i<2;++i){
        ensure(!owner.begin(i)&&owner.retire(i)&&owner.begin(i),"Command slot retirement failed");
        owner.cancel();
    }
}
void interrupted(Device& d){
    std::weak_ptr<Buffer> a,b;
    {
        QueueGate gate(d);
        {
            StagingBudget staging;
            Batch batch(d,staging);
            a=add(d,batch,4,0xc1);
            b=add(d,batch,16,0xd2);
            gate.hold();
            bool timeout=false;
            try{batch.flush(0);}catch(const std::runtime_error&){timeout=true;}
            gate.afterSubmit();
            bool rejected=false;
            try{batch.flush(0);}catch(const std::runtime_error&){rejected=true;}
            ensure(rejected,"An abandoned batch became ready on retry");
            ensure(timeout&&d.failedSubmissions.status()==VK_TIMEOUT&&d.failedSubmissions.pending()==1&&
                   !batch.submits,"Pending generation was reported ready");
        }
        ensure(!a.expired()&&!b.expired(),"Failed wait freed part of a pending batch");
        gate.release();
        STUDIO_VK(d.drain());
        auto first=a.lock(),last=b.lock();
        ensure(first&&last,"Storage lost during final confirmation");
        verify(*first,0xc1);verify(*last,0xd2);
    }
    d.destroy();
    ensure(a.expired()&&b.expired()&&d.teardown().released,"Staging survived final device teardown");
}
}

int main()try{
    studio::Device d;
    d.init({},true,UINT32_MAX,14);
    grouping(d);
    transient(d);
    commands(d);
    interrupted(d);
    studio::ensure(!d.validationErrors&&!d.validationWarnings,"Upload validation diagnostics");
    std::puts("uploads bounded=1 canceled=1 pending=2 retired=2");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Upload test: %s\n",e.what());return 1;
}
