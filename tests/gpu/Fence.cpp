// Isolated validation-layer reproducer. No graph, slot pool or generated
// synchronization. Only the host signal's position differs between runs.
#include "QueueGate.hpp"
#include <array>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

namespace {
using namespace studio;

void reportLayer(){
    uint32_t count{};
    STUDIO_VK(vkEnumerateInstanceLayerProperties(&count,nullptr));
    std::vector<VkLayerProperties> layers(count);
    STUDIO_VK(vkEnumerateInstanceLayerProperties(&count,layers.data()));
    for(const auto& layer:layers)if(std::string_view(layer.layerName)=="VK_LAYER_KHRONOS_validation"){
        std::printf("validation_layer=%u.%u.%u implementation=%u\n",VK_API_VERSION_MAJOR(layer.specVersion),
            VK_API_VERSION_MINOR(layer.specVersion),VK_API_VERSION_PATCH(layer.specVersion),layer.implementationVersion);
        return;
    }
    throw std::runtime_error("Validation layer unavailable");
}

// Known unsafe recording. The validation layer must diagnose these writes
// before submission. The application never executes this command buffer.
void conflict(Device& device){
    auto buffer=device.buffer(16,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=device.temporary;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    STUDIO_VK(vkAllocateCommandBuffers(device.dev,&alloc,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
    vkCmdFillBuffer(cmd,buffer.handle,0,16,11);
    vkCmdFillBuffer(cmd,buffer.handle,0,16,22);
    STUDIO_VK(vkEndCommandBuffer(cmd));
    vkFreeCommandBuffers(device.dev,device.temporary,1,&cmd);
}

void overwrite(Device& device,bool deferred){
    constexpr auto bytes=4*sizeof(uint32_t);
    auto buffer=device.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
    gpu::test::QueueGate gate(device);
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=device.temporary;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    STUDIO_VK(vkAllocateCommandBuffers(device.dev,&alloc,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
    vkCmdFillBuffer(cmd,buffer.handle,0,bytes,11);
    STUDIO_VK(vkEndCommandBuffer(cmd));

    VkFenceCreateInfo create{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence done{};
    STUDIO_VK(vkCreateFence(device.dev,&create,nullptr,&done));
    constexpr uint64_t value=1;
    constexpr VkPipelineStageFlags stages=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    timeline.waitSemaphoreValueCount=1;timeline.pWaitSemaphoreValues=&value;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,&timeline};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    submit.waitSemaphoreCount=1;submit.pWaitSemaphores=&gate.handle;submit.pWaitDstStageMask=&stages;
    if(!deferred)gate.signal();
    STUDIO_VK(vkQueueSubmit(device.queue,1,&submit,done));
    const auto status=vkGetFenceStatus(device.dev,done);
    if(deferred)gate.signal();
    STUDIO_VK(vkWaitForFences(device.dev,1,&done,VK_TRUE,10'000'000'000ull));
    ensure(!deferred||status==VK_NOT_READY,"Expected unresolved timeline wait");
    ensure(!device.validationErrors&&!device.validationWarnings,"Unexpected diagnostics before retirement");

    // The prior fence is the only dependency between the two fills. The
    // barrier after the second fill is solely for CPU visibility.
    device.immediate([&](VkCommandBuffer next){
        vkCmdFillBuffer(next,buffer.handle,0,bytes,22);
        VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        memory.srcStageMask=VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        memory.srcAccessMask=VK_ACCESS_2_TRANSFER_WRITE_BIT;
        memory.dstStageMask=VK_PIPELINE_STAGE_2_HOST_BIT;
        memory.dstAccessMask=VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        info.memoryBarrierCount=1;info.pMemoryBarriers=&memory;
        vkCmdPipelineBarrier2(next,&info);
    });
    vkFreeCommandBuffers(device.dev,device.temporary,1,&cmd);
    vkDestroyFence(device.dev,done,nullptr);
    buffer.invalidate();
    constexpr std::array<uint32_t,4> expected{22,22,22,22};
    ensure(std::memcmp(buffer.mapped,expected.data(),bytes)==0,"Wrong readback after fence");
}

} // namespace

int main(int argc,char** argv)try{
    const std::string_view mode=argc==2?argv[1]:"";
    studio::ensure(mode=="before"||mode=="after"||mode=="conflict","Use before, after or conflict");
    reportLayer();
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    if(mode=="conflict"){
        conflict(device);
        device.destroy();
        std::printf("conflict submitted=0 errors=%u warnings=%u\n",
                    device.validationErrors.load(),device.validationWarnings.load());
        return device.validationErrors||device.validationWarnings?1:0;
    }
    overwrite(device,mode=="after");
    device.destroy();
    std::printf("signal=%s retired=1 verified=16 errors=%u warnings=%u\n",argv[1],
                device.validationErrors.load(),device.validationWarnings.load());
    return device.validationErrors||device.validationWarnings?1:0;
}catch(const std::exception& e){
    std::fprintf(stderr,"%s\n",e.what());
    return 2;
}
