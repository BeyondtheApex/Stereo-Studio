#include "SharedInputs.hpp"
#include "gpu/interop/SharedBuffer.hpp"
#include "contracts/generated/Native.hpp"
#include "core/Check.hpp"
#include "runtime/resources/SharedSlots.hpp"
#include <atomic>
#include <chrono>
#include <thread>
#include <unordered_map>

namespace studio::bridge {
// Only an initial launch or the single reload reader calls poll(). The
// producer's callbacks and handle transfer never run on a live frame owner.
// All ownership transitions go through ready, including a failed import.
struct SharedInputs::Transfer {
    const std::string name,format;
    const uint64_t capacity;
    const std::shared_ptr<const StudioSharedSource> connector;
    std::atomic<bool> ready{};
#ifdef _WIN32
    struct Packet {wire::SharedBufferInfo info;gpu::interop::Handles handles;};
    std::vector<Packet> packets;
#endif

    explicit Transfer(const resources::RecordSource& s)
        :name(s.name),format(s.format),capacity(uint64_t(s.stride)*s.capacity),connector(s.device){
        ensure(connector&&connector->slots&&connector->open&&s.leases&&s.leases->size()==connector->slots,
               "Missing shared resource connector or receipt storage");
    }
    bool poll(){
#ifdef _WIN32
        if(ready.load(std::memory_order_acquire))return true;
        while(packets.size()<connector->slots){
            StudioSharedBufferInfo metadata{};
            gpu::interop::Handles handles;
            auto result=connector->open(name.c_str(),uint32_t(packets.size()),&metadata,handles.values.data());
            if(result==STUDIO_SHARED_PENDING){
                ensure(handles.values==decltype(handles.values){},"Pending shared input transferred handles");
                return false;
            }
            ensure(result==STUDIO_SHARED_READY,"Shared buffer handoff failed");
            wire::SharedBufferInfo info;
            ensure(native::unpack(metadata,info)&&info.capacityBytes==capacity,
                   "Shared buffer does not match declared record capacity");
            packets.push_back({info,std::move(handles)});
        }
        ready.store(true,std::memory_order_release);
        return true;
#else
        throw std::runtime_error("External device records require a supported transport");
#endif
    }
};

SharedInputs::SharedInputs(const resources::RecordSource& source)
    :name(source.name),transfer(std::make_shared<Transfer>(source)),leases(source.leases){}

PrepareInputs SharedInputs::prepare(std::span<const std::shared_ptr<SharedInputs>> banks){
    std::unordered_map<std::string,std::shared_ptr<Transfer>> pending;
    for(auto& bank:banks)if(bank->transfer)pending.emplace(bank->name,bank->transfer);
    if(pending.empty())return {};
    return [pending=std::move(pending)](const wire::ComputePlan& plan){
        for(auto& step:plan.steps){
            const auto* node=std::get_if<wire::ComputeKernel>(&step.value);
            if(!node)continue;
            for(auto& port:node->ports)if(port.publication){
                auto it=pending.find(port.publication->source);
                if(it==pending.end())continue;
                auto& source=*it->second;
                ensure(port.publication->format==source.format,"Mismatched shared input format");
                if(!source.poll())return false;
            }
        }
        return true;
    };
}

void SharedInputs::connect(Device& device,bool startup){
    if(!slots.empty())return;
#ifdef _WIN32
    ensure(gpu::interop::SharedBuffer::supported(device),"No shared buffer interop support");
    if(startup){
        // Cold launch may precede the broker's first packet. Bound that
        // race, including when a provider never comes online.
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!transfer->poll()){
            ensure(std::chrono::steady_clock::now()<end,"Shared input startup timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    ensure(transfer->ready.load(std::memory_order_acquire),"Shared input not staged by the reload reader");
    std::vector<std::shared_ptr<gpu::interop::SharedBuffer>> candidate;
    candidate.reserve(transfer->packets.size());
    try{
        for(auto& p:transfer->packets)
            candidate.push_back(gpu::interop::SharedBuffer::receive(device,p.info,std::move(p.handles)));
    }catch(...){
        transfer->packets.clear();
        transfer->ready.store(false,std::memory_order_release);
        throw;
    }
    slots.swap(candidate);
    transfer->packets.clear();
    transfer.reset();
#else
    throw std::runtime_error("External device records require a supported transport");
#endif
}
SharedInputs::State SharedInputs::acquire(gpu::Resources& pool,StudioSharedSlice sample,resources::Version version,gpu::Id& result)const{
#ifdef _WIN32
    const auto& link=slots.at(sample.slot);
    if(sample.ready<=link->issued())return State::Submitted;
    if(!leases->offered(sample))return State::Superseded;
    const auto producer=link->publish(version,sample.ready);
    uint64_t observed{};
    auto id=pool.tryExternal(link->view(),producer,producer.ready,link,name,&observed);
    if(!id){
        if(observed<=sample.ready)return State::Pending;
        leases->discard(sample);
        return State::Superseded;
    }
    result=*id;
    return State::Ready;
#else
    throw std::runtime_error("No external device records transport");
#endif
}
void SharedInputs::committed(StudioSharedSlice sample)const noexcept{
#ifdef _WIN32
    // A graph can prune an admitted but unused resource. Only a queued
    // release with this exact value creates a promise to the producer.
    if(slots[sample.slot]->issued()==sample.ready)leases->submitted(sample);
#endif
}
} // namespace studio::bridge
