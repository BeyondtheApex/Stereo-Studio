#include "DeferredOutput.hpp"
#include <algorithm>
#include <type_traits>

namespace studio {
DeferredOutput::Record::Record(DeferredOutput& owner,CaptureRing& ring,Capture& camera,Device& device,
                               uint32_t slot,uint64_t serial,const gpu::outputs::Target* endpoint,uint32_t targetIndex,
                               const ReadRequest& source,const FrozenInfo* delayed,CaptureVulkanDepth projection)
    :owner_(owner),slot_(slot),replay_(bool(delayed)){
    ensure(!owner.pending_.at(slot),"Encoder slot has not retired");
    ensure(delayed||(endpoint&&source.photo&&(!source.depth||endpoint->depth)),
           "A bound encoder needs an instantaneous linear color sample");
    auto& shot=staged_.shot;
    VkExtent2D extent;
    if(delayed){
        extent=delayed->extent;shot.layers=delayed->layers;
        shot.id=delayed->id;shot.version=delayed->version;shot.timeSeconds=delayed->seconds;
        shot.outputs=delayed->output;shot.timing=delayed->timing;
        if(delayed->depth)shot.vulkanDepth={{},delayed->clip.nearPlane,delayed->clip.farPlane,delayed->secondClip};
    }else{
        const auto& target=*endpoint;
        extent=target.extent;shot.layers=target.layers;
        shot.id=source.id;shot.version=source.version;shot.timeSeconds=source.seconds;
        shot.outputs=source.options;shot.timing=source.timing;
        if(target.depth)shot.vulkanDepth=projection;
    }
    shot.width=extent.width;shot.height=extent.height;
    shot.eye=shot.layers==1?CaptureEye::Mono:CaptureEye::Left;
    staged_.serial=serial;staged_.presentation=source.version;
    staged_.sampleSerial=delayed?delayed->frame:serial;
    ensure(staged_.sampleSerial<=serial,"Encoder cannot read a future display frame");
    const bool depth=delayed?delayed->depth:bool(endpoint->depth);
    ensure(!depth||(shot.outputs.exr&&shot.vulkanDepth.nearPlane>0&&
                   shot.vulkanDepth.farPlane>shot.vulkanDepth.nearPlane),"Bound depth needs EXR and a valid projection");
    const uint64_t bytes=uint64_t(shot.width)*shot.height*shot.layers*(depth?12:8);
    auto gate=camera.readbackGate(bytes,owner.stats_.heldBytes,owner.stats_.pending);
    ensure(gate!=ReadbackGate::Closed,"Encoder is closed");
    ensure(gate!=ReadbackGate::Oversized,"Bound readback exceeds capture snapshot budget");
    if(gate==ReadbackGate::Exact){
        ensure(!owner.paused_,"Exact encoding cannot pause submission");
        owner.advance(camera,serial,true);
    }
    if(gate==ReadbackGate::Exact||gate==ReadbackGate::Realtime)
        staged_.lease=ring.acquire(camera,device,extent,depth,shot.layers);
    if(!staged_.lease)return;
    for(auto& entry:owner.entries_)if(!entry.lease){destination_=&entry;break;}
    ensure(destination_,"Encoder ring lost an available entry");
    read_={targetIndex,&staged_.lease->colorBuffer(),depth?&staged_.lease->depthBuffer():nullptr};
}

void DeferredOutput::Record::submitted(Gap* following)noexcept{
    if(!destination_){
        if(replay_){++owner_.stats_.delayedRetries;return;}
        ++owner_.stats_.rejected;
        auto id=staged_.shot.id;
        owner_.preceding(staged_.serial).append(std::move(staged_.shot),1,id);
        return;
    }
    static_assert(std::is_nothrow_move_assignable_v<Entry>);
    if(following){
        owner_.stats_.rejected+=following->count;
        staged_.following.merge(*following);
    }
    *destination_=std::move(staged_);
    owner_.pending_[slot_]=destination_;
    auto& s=owner_.stats_;
    ++s.submitted;
    s.peakPending=std::max(s.peakPending,++s.pending);
    s.heldBytes+=destination_->lease->bytes();
    s.peakHeldBytes=std::max(s.peakHeldBytes,s.heldBytes);
    destination_=nullptr;
}

void DeferredOutput::Gap::append(CaptureFrame&& sample,uint64_t n,uint64_t last)noexcept{
    if(!count)first=std::move(sample);
    count+=n;
    lastID=last;
}

void DeferredOutput::Gap::report(Capture& camera){
    if(!count)return;
    camera.skipRange(first,count,lastID);
    count=0;
}

DeferredOutput::Gap& DeferredOutput::preceding(uint64_t serial)noexcept{
    Entry* previous=nullptr;
    for(auto& entry:entries_)if(entry.lease&&entry.serial<serial&&
        (!previous||previous->serial<entry.serial))previous=&entry;
    return previous?previous->following:leading_;
}

void DeferredOutput::release(Entry& entry){
    // Cancelling a job removes only that snapshot. Its following misses
    // still have to appear at the right position in the manifest.
    preceding(entry.serial).merge(entry.following);
    stats_.heldBytes-=entry.lease->bytes();
    --stats_.pending;
    entry.lease.reset();
}

void DeferredOutput::retire(uint32_t slot,uint64_t serial,uint64_t version,bool discard){
    auto& entry=pending_.at(slot);
    if(!entry)return;
    ensure(entry->serial==serial&&entry->presentation==version&&!entry->ready,
           "Encoder fence does not match the submitted snapshot");
    if(discard&&!entry->cancelled){entry->cancelled=true;++stats_.cancelled;}
    if(entry->cancelled)release(*entry);
    else entry->ready=true;
    entry=nullptr;
}

bool DeferredOutput::cancel(uint64_t version){
    for(auto& entry:entries_)if(entry.lease&&!entry.cancelled&&entry.shot.version==version){
        entry.cancelled=true;
        ++stats_.cancelled;
        if(entry.ready)release(entry);
        return true;
    }
    return false;
}

void DeferredOutput::advance(Capture& camera,uint64_t serial,bool flush){
    if(!flush&&paused_)return;
    leading_.report(camera);
    while(stats_.pending){
        Entry* first=nullptr;
        for(auto& entry:entries_)if(entry.lease&&(!first||entry.serial<first->serial))first=&entry;
        ensure(first,"Invalid encoder backlog");
        // Slots may retire out of order. Never submit a later camera sample first.
        if(!first->ready)return;
        stats_.maxLagFrames=std::max(stats_.maxLagFrames,serial-first->serial);
        stats_.heldBytes-=first->lease->bytes();
        --stats_.pending;
        const auto result=CaptureRing::retire(camera,first->shot,std::move(first->lease));
        if(result==CaptureResult::Accepted){
            ++stats_.accepted;
            stats_.maxSampleLagFrames=std::max(stats_.maxSampleLagFrames,serial-first->sampleSerial);
        }
        else if(result==CaptureResult::Dropped)++stats_.rejected;
        else throw std::runtime_error("Deferred output rejected by encoder");
        first->following.report(camera);
        if(!flush)return;
    }
}
} // namespace studio
