#include "dynamics/Dynamics.hpp"
#include "Download.hpp"
#include "SubmissionGate.hpp"
#include <string_view>

// Isolate the failure at the initial PBD upload. The world does not own a
// PhysicsBuffers instance yet. All commands and the backing particles are real.
namespace fault {
static const studio::PhysicsDevice* borrowed{};
static VkFence gateFence{},upload{};
static VkBuffer particle{};
static std::unique_ptr<studio_test::SubmissionGate> gate;
static unsigned waits{},destroyed{};
static bool premature{};

static void update(VkCommandBuffer cmd,VkBuffer buffer,VkDeviceSize offset,VkDeviceSize size,const void* data) {
    if(!particle)particle=buffer;
    vkCmdUpdateBuffer(cmd,buffer,offset,size,data);
}
static VkResult submit(physx::PxVulkanContext& context,const VkSubmitInfo& info,VkFence fence) {
    upload=fence;
    gate=std::make_unique<studio_test::SubmissionGate>(*borrowed,gateFence);
    return physx::PxSubmitVulkan(context,info,fence);
}
static VkResult wait(VkDevice d,uint32_t n,const VkFence* fences,VkBool32 all,uint64_t timeout) {
    if(n==1&&upload&&*fences==upload){
        ++waits;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return vkWaitForFences(d,n,fences,all,timeout);
}
static void destroy(VkDevice device,VkFence fence,const VkAllocationCallbacks* callbacks) {
    if(upload&&fence==upload){
        ++destroyed;
        if(gate&&gate->pending()){
            // A regression must fail without actually freeing a live fence.
            premature=true;
            gate->open();
            studio_test::vk(vkWaitForFences(device,1,&upload,VK_TRUE,UINT64_MAX),"drain premature release");
        }
    }
    vkDestroyFence(device,fence,callbacks);
}
} // namespace fault

#define vkCmdUpdateBuffer ::fault::update
#define PxSubmitVulkan ::fault::submit
#define vkWaitForFences ::fault::wait
#define vkDestroyFence ::fault::destroy
#include "dynamics/Dynamics.cpp"
#undef vkDestroyFence
#undef vkWaitForFences
#undef PxSubmitVulkan
#undef vkCmdUpdateBuffer

namespace {
using namespace studio_test;
void exercise(const PhysicsDevice& d,VkFence fence){
    fault::borrowed=&d;
    fault::gateFence=fence;
    PhysicsConfig config;
    config.enableFluid=true;
    bool caught=false;
    try{Physics world(d,config);}
    catch(const std::runtime_error& error){
        caught=std::string_view(error.what()).contains("PBD upload");
    }
    auto& owner=*d.failedSubmissions;
    const bool held=owner.status()==VK_ERROR_OUT_OF_HOST_MEMORY&&owner.pending()==1;
    const bool pending=held&&fault::gate&&fault::gate->pending()&&!fault::destroyed&&
                       vkGetFenceStatus(d.device,fault::upload)==VK_NOT_READY;
    VkMemoryRequirements memory{};
    if(pending&&fault::particle)vkGetBufferMemoryRequirements(d.device,fault::particle,&memory);
    fault::gate.reset();
    vk(vkDeviceWaitIdle(d.device),"retire physical upload");
    const bool retired=owner.retire(d.device,VK_SUCCESS)&&owner.pending()==0;
    std::printf("failed=%u held=%u premature=%u pending=%u live=%llu waits=%u destroyed=%u\n",
                unsigned(caught),unsigned(held),unsigned(fault::premature),unsigned(pending),
                static_cast<unsigned long long>(memory.size),fault::waits,fault::destroyed);
    check(caught&&held&&!fault::premature&&pending&&memory.size,"Failed PBD upload freed before completion");
    check(retired&&fault::waits==1&&fault::destroyed==1,"PBD retirement did not complete exactly once");
}
} // namespace

int main()try {
    {
        studio_test::TestDevice device;
        device.init(true,VK_API_VERSION_1_4,true,true);
        studio_test::Download io(device.borrowed);
        io.init();
        exercise(device.borrowed,io.fence);
    }
    studio_test::check(!studio_test::validationErrors&&!studio_test::validationWarnings,"Vulkan diagnostics");
    return 0;
} catch(const std::exception& e){
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
