#pragma once

#include "gpu/Device.hpp"
#include "capture/Capture.hpp"

#include <array>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace studio {

// Camera slots are independent of command buffers. One extra slot permits
// frame N+Frames to start its transfer while the encoder still owns frame N.
// Request it lazily. Photon accumulation has separate, overlapping storage.
class CaptureRing {
    struct Slot {
        Buffer color,z;
        bool busy{}; // Held either by an in-flight command or by the encoder.
    };
    std::array<Slot,Frames+1> slots{};
    std::mutex mutex;
    std::condition_variable available;

    static void prepare(Device& vk,Slot& slot,std::size_t pixels,bool depth) {
        auto fit=[&](Buffer& plane,VkDeviceSize bytes) {
            if(plane.bytes==bytes)return;
            plane.clear();
            if(bytes)plane=vk.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
        };
        fit(slot.color,8*pixels);
        fit(slot.z,depth?4*pixels:0);
    }
    static bool canEdit(const Buffer& plane) {
        VkMemoryPropertyFlags props{};
        vmaGetAllocationMemoryProperties(plane.allocator,plane.allocation,&props);
        constexpr auto both=VK_MEMORY_PROPERTY_HOST_CACHED_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        return (props&both)==both;
    }
    void release(Slot& slot) {
        std::lock_guard lock(mutex);
        slot.busy=false;
        available.notify_all();
    }
public:
    struct Ticket final : CaptureReadback {
        CaptureRing& ring;
        Slot& slot;
        Ticket(CaptureRing& ring_,Slot& slot_):ring(ring_),slot(slot_){}
        ~Ticket() override {ring.release(slot);}
        Ticket(const Ticket&)=delete;
        Ticket& operator=(const Ticket&)=delete;
        Buffer& colorBuffer(){return slot.color;}
        Buffer& depthBuffer(){return slot.z;}
        VkDeviceSize bytes()const noexcept{return slot.color.bytes+slot.z.bytes;}
    };
    using Lease=std::unique_ptr<Ticket>;

    // Declare this ring before the frame array. Frame tickets are destroyed
    // first on error. Remaining owners then belong only to background jobs.
    ~CaptureRing(){
        std::unique_lock lock(mutex);
        available.wait(lock,[&]{
            for(const auto& slot:slots)if(slot.busy)return false;
            return true;
        });
    }
    void reset(){
        std::lock_guard lock(mutex);
        for(auto& slot:slots)if(!slot.busy) {
            slot.color.clear();
            slot.z.clear();
        }
    }
    void warmup(Device& vk,VkExtent2D extent,bool depth,uint32_t layers=2){
        std::lock_guard lock(mutex);
        for(std::size_t i=0;i<Frames;i++)if(!slots[i].busy)
            prepare(vk,slots[i],std::size_t(extent.width)*extent.height*layers,depth);
    }
    Lease acquire(Capture& camera,Device& vk,VkExtent2D extent,bool depth,uint32_t layers=2){
        ensure(layers==1||layers==2,"Expected one or two camera layers");
        const std::size_t pixels=std::size_t(extent.width)*extent.height*layers;
        const auto gate=camera.readbackGate(pixels*(depth?12u:8u));
        ensure(gate!=ReadbackGate::Oversized,"Camera readback exceeds capture snapshot budget");
        ensure(gate!=ReadbackGate::Closed,"Camera is closed");
        if(gate==ReadbackGate::Saturated)return {};
        std::unique_lock lock(mutex);
        Slot* selected{};
        auto find=[&]{
            for(auto& slot:slots)if(!slot.busy){selected=&slot;return true;}
            return false;
        };
        if(gate==ReadbackGate::Exact)available.wait(lock,find);
        else if(!find())return {};
        auto ticket=std::make_unique<Ticket>(*this,*selected);
        selected->busy=true;
        lock.unlock();
        prepare(vk,*selected,pixels,depth);
        return ticket;
    }

    // Called after the frame fence. Never return a mapped buffer to the
    // renderer until all workers have stopped reading and editing its pixels.
    static CaptureResult retire(Capture& camera,CaptureFrame& shot,Lease ticket) {
        if(!ticket) {
            camera.skip(shot); // Preserve manifest order with earlier in-flight frames.
            return CaptureResult::Dropped;
        }
        auto& color=ticket->colorBuffer();
        auto& depth=ticket->depthBuffer();
        const auto pixels=std::size_t(shot.width)*shot.height*shot.layers;
        ensure((shot.layers==1||shot.layers==2)&&color.bytes==pixels*8&&(!depth.handle||depth.bytes==pixels*4),
               "Capture metadata does not match its immutable readback");
        color.invalidate();
        ticket->rgba={static_cast<std::uint16_t*>(color.mapped),pixels*4};
        if(depth.handle){
            depth.invalidate();
            ticket->depth={static_cast<float*>(depth.mapped),pixels};
        }
        if(canEdit(color)&&(!depth.handle||canEdit(depth)))
            return camera.submitReadback(shot,std::move(ticket));
        // Avoid in-place host writes on non-coherent or uncached mappings.
        shot.rgba=ticket->rgba;
        shot.vulkanDepth.samples=ticket->depth;
        return camera.submit(shot);
    }
};

} // namespace studio
