#include "Commands.hpp"
#include "gpu/Device.hpp"

namespace studio::gpu {
namespace {
void require(bool value,const char* reason){if(!value)throw std::invalid_argument(reason);}
}
struct Commands::State final:DeferredOwner<State> {
    struct Slot {
        VkCommandPool pool{};
        VkCommandBuffer cmd{};
        TimelinePoint submitted{};
    };
    Device& device;
    Graph graph;
    std::vector<Slot> slots;
    uint32_t active=UINT32_MAX;
    State(Device& d,Queue owner,uint32_t count):DeferredOwner(d.dev),device(d),graph(owner),slots(count){}
    ~State(){
        for(auto& s:slots)if(s.pool)vkDestroyCommandPool(device.dev,s.pool,nullptr);
    }
    void allocate(Slot& slot){
        if(slot.cmd)return;
        if(!slot.pool){
            VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            info.queueFamilyIndex=graph.queue().family;
            STUDIO_VK(vkCreateCommandPool(device.dev,&info,nullptr,&slot.pool));
        }
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool=slot.pool;
        alloc.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(device.dev,&alloc,&slot.cmd));
    }
};
Commands::Commands(Device& device,Queue owner,uint32_t slots){
    require(device.owns(owner)&&slots,"Invalid command slot count or queue owner");
    state=std::make_unique<State>(device,owner,slots);
}
Commands::~Commands(){
    auto& device=state->device;
    for(auto& s:state->slots)if(s.submitted){
        auto result=device.finish(s.submitted);
        if(!terminal(result)){
            retain(device.failedSubmissions,state,result);
            return;
        }
    }
}
bool Commands::begin(uint32_t slot){
    auto& s=*state;
    require(s.active==UINT32_MAX,"Another command slot is recording");
    auto& next=s.slots.at(slot);
    if(next.submitted)return false;
    s.graph.reset();
    s.allocate(next);
    s.active=slot;
    return true;
}
Graph& Commands::graph(){return state->graph;}
TimelinePoint Commands::commit(const char* source){
    auto& s=*state;
    require(s.active!=UINT32_MAX&&source&&*source,"Missing command slot or submission label");
    auto& slot=s.slots[s.active];
    const auto start=s.device.recordStart();
    s.graph.compile();
    STUDIO_VK(vkResetCommandPool(s.device.dev,slot.pool,0));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    STUDIO_VK(vkBeginCommandBuffer(slot.cmd,&begin));
    s.graph.record(slot.cmd);
    STUDIO_VK(vkEndCommandBuffer(slot.cmd));
    QueueBatch work{.source=source,.command=slot.cmd,.graph=&s.graph,.recordStart=start,.slot=s.active};
    STUDIO_VK(s.device.submit(work,slot.submitted));
    s.active=UINT32_MAX;
    return slot.submitted;
}
void Commands::cancel(){
    auto& s=*state;
    require(s.active!=UINT32_MAX&&!s.graph.completion(),"No unsubmitted graph to cancel");
    s.graph.reset();
    s.active=UINT32_MAX;
}
TimelinePoint Commands::pending(uint32_t slot)const{return state->slots.at(slot).submitted;}
bool Commands::retire(uint32_t slot){
    auto& s=*state;
    require(s.active!=slot,"Cannot retire an active command buffer");
    auto& point=s.slots.at(slot).submitted;
    if(point){
        // Downstream receipts often cover our submission on this queue.
        // Reuse that acquired prefix or make one nonblocking poll.
        auto result=s.device.wait(point,0);
        if(result==VK_TIMEOUT)return false;
        STUDIO_VK(result);
        point={};
    }
    return true;
}
}
