#include "TestFrame.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "runtime/Jobs.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <semaphore>
#include <thread>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::test;
using Clock=std::chrono::steady_clock;
using Index=Resources::Index;
constexpr VkDeviceSize testBudget=8u<<20;
constexpr auto usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
static_assert(!std::is_copy_constructible_v<Growth>&&std::is_nothrow_move_constructible_v<Growth>);

template<class T>
void waitForTest(jobs::Ticket<T>& ticket){
    const auto until=Clock::now()+std::chrono::seconds(15);
    while(!ticket.ready()){
        ensure(Clock::now()<until,"Growth fixture worker timed out");
        std::this_thread::yield();
    }
}
Index start(Resources& p,Frame& frame,VkDeviceSize capacity=64){
    auto index=p.buffer(capacity,usage,Owner::Persistent,"Growable");
    frame.graph.reset();p.begin(frame.graph,0);
    p.fill(p.bind(index),11,0,16);
    frame.submit(p);frame.finish(p,0);
    return index;
}
void expect(Resources& p,ReadTicket ticket,uint32_t value){
    auto data=p.read(ticket);
    ensure(data.size()==16,"Unexpected growth read size");
    for(size_t i=0;i<data.size();i+=4){
        uint32_t word{};
        std::memcpy(&word,data.data()+i,4);
        ensure(word==value,"Growth copied an outdated publication");
    }
}
// Keep both slots' descriptor sets live while switching the persistent
// allocation. Frame 2 may still read the old buffer while frame 3
// records the copy and switches its descriptor to the replacement.
void computeMigration(Device& device){
    using namespace studio::gpu::compute;
    constexpr uint32_t spirv[]{
#include "test_compute_consume.inc"
    };
    constexpr std::array access{Use::StorageRead,Use::StorageUpdate};
    constexpr uint32_t before=29,after=61,guard=0xddddddddu;
    constexpr uint32_t params[]{after,64,0x3a44e17du,1013904223u};
    Pipeline pipeline(device.dev,device.props.limits,Module{spirv,"consume",{64,1,1},access,sizeof(params)});
    Frame first(device),second(device);
    Frame* frames[]{&first,&second};
    std::array<std::optional<Dispatch>,2> commands;
    std::array<ReadTicket,2> reads{};
    Resources p(device,2);
    Jobs worker(1);
    constexpr auto storage=usage|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    constexpr VkDeviceSize oldBytes=(before+2)*4,newBytes=(after+2)*4;
    auto input=p.buffer(oldBytes,storage,Owner::Persistent,"Growable compute input");
    auto output=p.buffer(after*4,storage,Owner::Slot,"Per-slot compute result");
    std::array<uint32_t,after+2> words{before,before};
    for(uint32_t i=0;i<after;++i)words[i+2]=i*257u+3u;
    const auto payload=std::as_bytes(std::span(words));
    std::optional<jobs::Ticket<Growth>> job;
    uint64_t generation{};
    uint32_t writes{};
    auto check=[&](uint32_t i){
        auto slot=i%2;
        frames[slot]->finish(p,slot);
        auto data=p.read(reads[slot]);
        ensure(data.size()==after*4,"Unexpected compute result size");
        for(uint32_t j=0;j<after;++j){
            uint32_t word{};
            std::memcpy(&word,data.data()+j*4,4);
            auto expected=(j<before||i>=2)?((words[j+2]^params[2])*1664525u)+params[3]:guard;
            ensure(word==expected,"Compute consumed stale, missing or uninitialized payload");
        }
    };
    for(uint32_t i=0;i<6;++i){
        auto slot=i%2;
        auto& frame=*frames[slot];
        auto& graph=frame.graph;
        if(i>=2)check(i-2);
        graph.reset();p.begin(graph,slot);
        Id data;
        if(i==2){
            waitForTest(*job);
            auto prepared=job->take(generation);
            data=p.migrate(std::move(prepared));
            p.fill(data,after,4,4);
            p.upload(data,payload.subspan(oldBytes),oldBytes);
        }else data=p.bind(input);
        if(!i)p.upload(data,payload.first(oldBytes));
        auto result=p.bind(output);
        p.fill(result,guard);
        std::array bindings{Binding{data,access[0]},Binding{result,access[1]}};
        auto& cmd=commands[slot];
        if(i)rejects([&]{commands[1-slot]->rebind(graph,bindings,p);},"Edited other slot while pending");
        if(!cmd)cmd.emplace(pipeline,graph,bindings,params,pipeline.groupsForElements(after),&p);
        else{
            if(i<4)rejects([&]{cmd->add(graph,"Stale descriptor",bindings);},"Old SSBO descriptor survived migration");
            auto changed=cmd->rebind(graph,bindings,p);
            ensure(changed==uint32_t(i<4),"Unexpected descriptor update count after migration");
            writes+=changed;
        }
        cmd->add(graph,"Read migrated payload",bindings);
        rejects([&]{cmd->rebind(graph,bindings,p);},"Queued descriptor set was mutable");
        reads[slot]=p.readback(result);
        frame.submit(p);
        if(!i){
            auto request=p.requestGrowth(input,newBytes,testBudget);
            generation=request.generation();
            job=worker.trySubmit(generation,std::move(request));
            ensure(bool(job),"Missing compute growth job");
        }
    }
    check(4);check(5);
    ensure(p.stats().migrations==1&&p.stats().migratedBytes==oldBytes&&p.stats().uploadBytes==newBytes&&
           first.submissions+second.submissions==6&&writes==2,"Unexpected compute migration traffic");
    std::printf("compute migration slots=2 submissions=6 migrated=%llu descriptor_writes=%u\n",
                p.stats().migratedBytes,writes);
}
void inheritance(Device& device){
    Frame frame(device),other(device);
    Resources p(device,1),foreign(device,1);
    auto index=start(p,frame);
    start(foreign,other);
    std::binary_semaphore entered(0),proceed(0);
    Jobs worker(1);
    auto request=p.requestGrowth(index,256,testBudget);
    const auto generation=request.generation();
    auto job=worker.trySubmit(generation,[req=std::move(request),&entered,&proceed](std::stop_token stop)mutable{
        entered.release();
        if(!proceed.try_acquire_for(std::chrono::seconds(10)))throw std::runtime_error("Gate timed out");
        return req(stop);
    });
    ensure(job&&entered.try_acquire_for(std::chrono::seconds(10)),"Worker not admitted");
    try{
        // Advance the original allocation while the request is outstanding.
        // No blocking take, frame dependency or early copy is required.
        ensure(!job->ready()&&p.pendingGrowth().queued==1,"Early growth publication");
        auto spare=foreign.requestGrowth(index,128,testBudget);
        auto noRoom=worker.trySubmit(spare.generation(),std::move(spare));
        ensure(!noRoom&&spare.generation()&&foreign.pendingGrowth().queued==1,
               "Backpressure consumed a request");
        frame.graph.reset();p.begin(frame.graph,0);
        auto live=p.bind(index);
        auto old=frame.graph.resource(live).buffer;
        ensure(old.bytes==64,"Preparation changed the live capacity");
        p.fill(live,22,0,16);
        p.fill(live,33,48,16);
        frame.submit(p);frame.finish(p,0);
    }catch(...){proceed.release();throw;}
    proceed.release();
    waitForTest(*job);
    auto prepared=job->take(generation);
    ensure(prepared.ready()&&p.pendingGrowth().ready==1&&prepared.generation()==generation,
           "Missing ready growth result");
    rejects([&]{(void)prepared({});},"Repeating a prepared allocation");
    other.graph.reset();foreign.begin(other.graph,0);
    rejects([&]{foreign.migrate(std::move(prepared));},"Accepting another pool's allocation");
    foreign.cancel();
    frame.graph.reset();p.begin(frame.graph,0);
    auto current=p.migrate(std::move(prepared));
    rejects([&]{p.migrate(std::move(prepared));},"Repeated growth consumption");
    ensure(!prepared.ready()&&!p.pendingGrowth().reservedBytes&&frame.graph.resource(current).buffer.bytes==256,
           "Pending growth was not consumed exactly once");
    auto x=p.readback(current,16),y=p.readback(current,16,48);
    frame.submit(p);frame.finish(p,0);
    expect(p,x,22);expect(p,y,33);
    ensure(p.stats().migratedBytes==32&&p.stats().migrations==1,"Growth did not use the latest valid intervals");
}
void stale(Device& device){
    Frame frame(device);
    Resources p(device,1);
    auto index=start(p,frame);
    Jobs worker(1);
    auto previous=p.requestGrowth(index,128,testBudget);
    auto earlier=previous.generation();
    auto current=p.requestGrowth(index,256,testBudget);
    auto now=current.generation();
    ensure(earlier!=now&&p.pendingGrowth().queued==1,"Duplicate generation");
    rejects([&]{(void)previous({});},"Stale queued request allocated");
    auto ticket=worker.trySubmit(now,std::move(current));
    ensure(bool(ticket),"No generation ticket");
    waitForTest(*ticket);
    try{(void)ticket->take(earlier);ensure(false,"Wrong session generation");}
    catch(const jobs::Superseded&){}
    p.cancelGrowth(index);
    auto ready=p.requestGrowth(index,128,testBudget)({});
    auto late=p.requestGrowth(index,256,testBudget)({});
    ensure(!ready.ready()&&late.ready()&&p.pendingGrowth().ready==1,"Ready candidate not retired");
    frame.graph.reset();p.begin(frame.graph,0);
    rejects([&]{p.migrate(std::move(ready));},"Superseded buffer became active");
    auto candidate=p.migrate(std::move(late));
    p.fill(candidate,55);
    frame.record();p.cancel();
    ensure(!p.stats().migrations&&!p.pendingGrowth().reservedBytes,"Canceled recording published a candidate");
    p.begin(frame.graph,0);
    const auto original=p.bind(index);
    ensure(frame.graph.resource(original).buffer.bytes==64,"Lost old allocation on cancellation");
    auto ticket2=p.readback(original,16);
    frame.submit(p);frame.finish(p,0);expect(p,ticket2,11);

    auto stopped=p.requestGrowth(index,512,testBudget);
    std::stop_source stop;stop.request_stop();
    rejects([&]{(void)stopped(stop.get_token());},"Canceled worker allocation");
    {auto abandoned=p.requestGrowth(index,512,testBudget);}
    {auto unused=p.requestGrowth(index,512,testBudget)({});}
    ensure(!p.pendingGrowth().reservedBytes,"Abandoned allocation retained a budget");
}
void budget(Device& device){
    Frame first(device),second(device);
    Resources p(device,2);
    auto x=p.buffer(64,usage,Owner::Persistent),y=p.buffer(64,usage,Owner::History);
    auto scratch=p.buffer(4096,usage);
    auto image=p.image({32,32},VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    p.begin(first.graph,0);
    p.fill(p.bind(x),1);p.fill(p.bind(y),2);
    first.submit(p);first.finish(p,0);
    const auto live=p.stats().allocatedBytes;
    auto trial=p.requestGrowth(x,4096,UINT64_MAX);
    const auto headroom=p.pendingGrowth().reservedBytes;
    ensure(headroom>=4096,"Invalid physical reservation");
    p.cancelGrowth(x);
    rejects([&]{p.requestGrowth(x,4096,live+headroom-1);},"Underbudget request accepted");
    auto valid=p.requestGrowth(x,4096,live+headroom)({});
    rejects([&]{p.requestGrowth(y,2048,UINT64_MAX);},"Concurrent growth exceeded active budget");
    rejects([&]{p.requestGrowth(x,8192,live+headroom);},"Overcommitted replacement accepted");
    first.graph.reset();p.begin(first.graph,0);
    rejects([&]{p.bind(scratch);},"Slot allocation exceeded reservation");
    rejects([&]{p.bind(image);},"Image allocation exceeded reservation");
    auto current=p.bind(x);
    rejects([&]{p.readback(current);},"Staging allocation exceeded reservation");
    p.cancel();
    ensure(valid.ready()&&p.stats().allocatedBytes==live,"Failed admission discarded live state");
    p.begin(first.graph,0);
    auto replacement=p.migrate(std::move(valid));
    rejects([&]{p.readback(replacement);},"Staging allocation bypassed a claimed reservation");
    first.submit(p);
    p.begin(second.graph,1);
    rejects([&]{p.bind(scratch);},"In-flight growth lost its budget before fence retirement");
    p.cancel();
    first.finish(p,0);
    ensure(!p.pendingGrowth().reservedBytes&&p.stats().peakBytes<=live+headroom,
           "Growth exceeded its peak reservation");
    std::printf("budget live=%llu reserved=%llu peak=%llu\n",live,headroom,p.stats().peakBytes);
    p.begin(second.graph,1);
    p.fill(p.bind(scratch),42); // budget is released only after retirement
    second.submit(p);second.finish(p,1);
}
void superseded(Device& device){
    Frame frame(device);
    Resources p(device,1);
    auto index=start(p,frame);
    std::binary_semaphore published(0),deliver(0);
    Jobs worker(1);
    auto request=p.requestGrowth(index,128,testBudget);
    const auto generation=request.generation();
    auto old=worker.trySubmit(generation,[req=std::move(request),&published,&deliver](std::stop_token stop)mutable{
        auto candidate=req(stop);
        published.release();
        if(!deliver.try_acquire_for(std::chrono::seconds(10)))throw std::runtime_error("Late result timed out");
        return candidate;
    });
    ensure(old&&published.try_acquire_for(std::chrono::seconds(10)),"No in-flight worker result");
    auto updated=p.requestGrowth(index,256,testBudget)({});
    deliver.release();
    waitForTest(*old);
    auto late=old->take(generation);
    ensure(!late.ready()&&updated.ready()&&p.pendingGrowth().ready==1,"Late result revoked newer reservation");
    frame.graph.reset();p.begin(frame.graph,0);
    rejects([&]{p.migrate(std::move(late));},"Retired publication from worker was consumed");
    auto current=p.migrate(std::move(updated));
    auto ticket=p.readback(current,16);
    frame.submit(p);frame.finish(p,0);expect(p,ticket,11);
}
void shutdown(Device& device){
    Frame frame(device);
    Resources p(device,1);
    auto index=start(p,frame);
    auto request=p.requestGrowth(index,1024,testBudget);
    std::binary_semaphore entered(0);
    const auto generation=request.generation();
    std::optional<jobs::Ticket<Growth>> ticket;
    {
        Jobs worker(1);
        ticket=worker.trySubmit(generation,[req=std::move(request),&entered](std::stop_token stop)mutable{
            auto prepared=req(stop);
            entered.release();
            const auto until=Clock::now()+std::chrono::seconds(10);
            while(!stop.stop_requested()){
                ensure(Clock::now()<until,"Worker shutdown missed cancellation");
                std::this_thread::yield();
            }
            return prepared; // background publication must discard it
        });
        ensure(ticket&&entered.try_acquire_for(std::chrono::seconds(10)),"No worker during shutdown test");
    }
    ensure(ticket->ready(),"Executor did not join its growth job");
    try{(void)ticket->take(generation);ensure(false,"Canceled job published");}
    catch(const jobs::Cancelled&){}
    ensure(!p.pendingGrowth().reservedBytes,"Shutdown leaked a reservation");
}
void unloading(Device& device){
    Frame frame(device);
    Jobs worker(1);
    std::optional<Growth> queued,ready;
    {
        Resources p(device,1);
        const auto a=p.buffer(64,usage,Owner::Persistent),b=p.buffer(64,usage,Owner::Persistent);
        p.begin(frame.graph,0);
        p.fill(p.bind(a),3);p.fill(p.bind(b),4);
        frame.submit(p);frame.finish(p,0);
        queued.emplace(p.requestGrowth(a,128,testBudget));
        ready.emplace(p.requestGrowth(b,128,testBudget)({}));
    }
    rejects([&]{(void)(*queued)({});},"Unloaded pool reached the device");
    ensure(!ready->ready(),"Unloading left a published device allocation");
    // Race pool destruction against real VMA allocation. If ready wins, the
    // parked job result must still be revoked before it reaches the owner.
    uint32_t overlap{},late{},canceled{};
    for(uint32_t i=0;i<6;++i){
        auto p=std::make_unique<Resources>(device,1);
        auto index=start(*p,frame,1u<<20);
        auto request=p->requestGrowth(index,16u<<20,64u<<20);
        const auto generation=request.generation();
        auto job=worker.trySubmit(generation,std::move(request));
        ensure(bool(job),"Unload worker unavailable");
        const auto limit=Clock::now()+std::chrono::seconds(10);
        while(!job->ready()&&!p->pendingGrowth().allocating){
            ensure(Clock::now()<limit,"No pending growth");
            std::this_thread::yield();
        }
        overlap+=bool(p->pendingGrowth().allocating);
        p.reset();
        waitForTest(*job);
        try{
            auto retired=job->take(generation);
            ensure(!retired.ready(),"Job escaped pool destruction");
            ++late;
        }catch(const std::invalid_argument&){++canceled;}
    }
    ensure(late+canceled==6,"Incomplete unload accounting");
    std::printf("unload attempts=%u observed_active=%u late=%u canceled=%u\n",late+canceled,overlap,late,canceled);
}
}
int main(){
    try{
        studio::Device device;
        device.init({},true,UINT32_MAX,14);
        {
            studio::gpu::Resources observer(device,1);
            const auto before=observer.allocatorStats();
            computeMigration(device);inheritance(device);stale(device);superseded(device);
            budget(device);shutdown(device);unloading(device);
            const auto after=observer.allocatorStats();
            studio::ensure(after.allocations==before.allocations&&after.allocationBytes==before.allocationBytes,
                           "Growth leaked device allocations");
            std::printf("vma allocations=%llu bytes=%llu\n",after.allocations,after.allocationBytes);
        }
        device.destroy();
        studio::ensure(!device.validationErrors&&!device.validationWarnings,"Growth validation diagnostics");
        return 0;
    }catch(const std::exception& e){
        std::fprintf(stderr,"GPU growth: %s\n",e.what());
        return 1;
    }
}
