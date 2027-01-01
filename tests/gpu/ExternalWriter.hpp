#pragma once
#include "gpu/Device.hpp"
#include "gpu/interop/SharedBuffer.hpp"

namespace studio::gpu::test {
// Test producer. The engine never sees this device, command pool, CPU
// payload, or command buffer. Only the NT payloads cross the boundary.
class ExternalWriter final {
    Device& d;
    VkCommandBuffer cmd{};
    TimelinePoint point{};
    uint64_t sent{};
public:
    const std::shared_ptr<interop::SharedBuffer> link;
    explicit ExternalWriter(Device& device,uint32_t bytes)
        :d(device),link(interop::SharedBuffer::allocate(device,bytes)){}
    ExternalWriter(const ExternalWriter&)=delete;
    void finish(){
        if(!cmd)return;
        if(point)STUDIO_VK(d.wait(point,5'000'000'000));
        vkFreeCommandBuffers(d.dev,d.temporary,1,&cmd);
        cmd={};point={};
    }
    ~ExternalWriter(){
        if(cmd&&(!point||terminal(d.finish(point))))vkFreeCommandBuffers(d.dev,d.temporary,1,&cmd);
    }
    void send(std::span<const std::byte> bytes,uint64_t next){
        finish();
        ensure(bytes.size()==link->view().bytes&&bytes.size()<=65536&&next>sent,"Invalid publication");
        VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        a.commandPool=d.temporary;a.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(d.dev,&a,&cmd));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
        constexpr Access writes{VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT};
        if(sent)link->acquire(cmd,writes);
        vkCmdUpdateBuffer(cmd,link->view().handle,0,bytes.size(),bytes.data());
        link->release(cmd,writes);
        STUDIO_VK(vkEndCommandBuffer(cmd));
        QueueBatch batch{"external-writer",cmd};
        if(sent){
            batch.wait.semaphore=link->returned(sent).timeline;
            batch.wait.value=sent;
            batch.wait.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        }
        batch.signal.semaphore=link->ready(next).timeline;
        batch.signal.value=next;
        batch.signal.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        STUDIO_VK(d.submit(batch,point));
        sent=next;
    }
};
} // namespace studio::gpu::test
