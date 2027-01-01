#include "../QueueGate.hpp"
#include "../TestFrame.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "gpu/graph/Transfers.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using namespace studio::gpu::test;
constexpr auto bytes=64u*sizeof(uint32_t);
constexpr auto usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr uint32_t code[]{
#include "test_compute_consume.inc"
};
constexpr std::array access{Use::StorageRead,Use::StorageWrite};
constexpr uint32_t params[]{64,64,0x3a44e17du,1013904223u};

// Versions share one monotonically signaled timeline. The payload remains
// immutable until the last consuming submission releases its reference.
struct Packet {
    Buffer data;
    std::shared_ptr<QueueGate> clock;
    Producer origin;
    Packet(Device& d,std::shared_ptr<QueueGate> timeline,uint64_t version):
        data(d.buffer(8+bytes,usage)),clock(std::move(timeline)),
        origin{queue(d),{VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT},version,91,3}{}
    TimelinePoint point()const{return {clock->handle,origin.version};}
    BufferView view()const{return {data.handle,0,data.bytes,data.usage,{},data.identity};}
};
using Payload=std::shared_ptr<Packet>;
std::optional<Id> acquire(Resources& pool,const Payload& payload){
    return pool.tryExternal(payload->view(),payload->origin,payload->point(),payload,"External input");
}
void enqueue(Resources& pool,Frame& writer,const Payload& packet,uint32_t value,VkSemaphore gate={}){
    pool.begin(writer.graph,0);
    auto target=gpu::bind(writer.graph,"Provider payload",packet->data);
    pool.fill(target,64,0,8);
    pool.fill(target,value,8,bytes);
    writer.submit(pool,gate,packet->point());
}
void finishProducer(Resources& pool,Frame& writer,const Payload& packet){
    writer.finish(pool,0);
    // The producer fence retires command storage. The test's readiness
    // assertion concerns a different object. Establish it explicitly,
    // outside the measured section, without changing the consumer policy.
    const auto point=packet->point();
    uint64_t observed{};
    STUDIO_VK(vkGetSemaphoreCounterValue(writer.device.dev,point.timeline,&observed));
    if(observed<point.value){
        VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        info.semaphoreCount=1;info.pSemaphores=&point.timeline;info.pValues=&point.value;
        const auto begin=std::chrono::steady_clock::now();
        STUDIO_VK(vkWaitSemaphores(writer.device.dev,&info,2'000'000'000ull));
        const auto elapsed=std::chrono::steady_clock::now()-begin;
        std::printf("fixture_signal=%llu first_observed=%llu wait_us=%.3f\n",point.value,observed,
                    std::chrono::duration<double,std::micro>(elapsed).count());
    }
}
ReadTicket consume(const Pipeline& pipeline,Resources& pool,Resources::Index output,Graph& graph,Id input){
    auto result=pool.bind(output);
    const std::array ports{Binding{input,access[0]},Binding{result,access[1]}};
    Dispatch op(pipeline,graph,ports,params,Groups{1,1,1},&pool);
    op.add(graph,"Read publication",ports);
    auto ticket=pool.readback(result);
    graph.compile();
    const auto before=graph.barriersBefore(0);
    ensure(std::ranges::any_of(before,[&](const Transition& t){
        return t.id==input.index&&t.hazards().readAfterWrite&&
               (t.src.memory.access&VK_ACCESS_2_TRANSFER_WRITE_BIT)&&
               (t.dst.memory.access&VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    }),"Readiness query replaced the producer dependency");
    return ticket;
}
void verify(Resources& pool,ReadTicket ticket,uint32_t value){
    auto data=pool.read(ticket);
    ensure(data.size()==bytes,"External output size mismatch");
    const uint32_t expected=((value^params[2])*1664525u)+params[3];
    for(unsigned i=0;i<64;++i){
        uint32_t actual{};
        std::memcpy(&actual,data.data()+i*4,4);
        ensure(actual==expected,"Stale or overwritten published data");
    }
}

void run(Device& device){
    Pipeline pipeline(device.dev,device.props.limits,Module{code,"consume",{64,1,1},access,sizeof(params)});
    auto clock=std::make_shared<QueueGate>(device);
    auto older=std::make_shared<Packet>(device,clock,1);
    auto next=std::make_shared<Packet>(device,clock,2);
    QueueGate producerGate(device),hold(device);
    Frame writer(device),fallback(device),first(device),second(device);
    Resources provider(device,1),pool(device,2);
    const auto output=pool.buffer(bytes,usage|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    enqueue(provider,writer,older,11);
    finishProducer(provider,writer,older);
    auto& graph=fallback.graph;
    pool.begin(graph,0);
    auto wrong=next->origin;
    wrong.queue.family=VK_QUEUE_FAMILY_IGNORED;
    rejects([&]{pool.tryExternal(next->view(),wrong,next->point(),next);},"Foreign queue queried");
    rejects([&]{pool.tryExternal(next->view(),next->origin,{},next);},"Missing timeline accepted");
    rejects([&]{pool.tryExternal(next->view(),next->origin,{clock->handle,0},next);},"Zero point accepted");
    rejects([&]{pool.tryExternal(next->view(),next->origin,next->point(),{});},"Unpinned timeline accepted");
    // Version two has not even been submitted. The fallback must run
    // through completion before the producer can signal version two.
    for(unsigned i=0;i<16;++i)ensure(!acquire(pool,next),"Future version accepted");
    ensure(next.use_count()==1&&graph.resources().empty()&&graph.tasks().empty(),"Pending input changed the graph");
    // Timeline readiness alone cannot make an invalid producer usable.
    auto invalid=older->origin;
    invalid.version=0;
    rejects([&]{pool.tryExternal(older->view(),invalid,older->point(),older);},"Unversioned ready input");
    invalid=older->origin;
    invalid.writes.access=VK_ACCESS_2_TRANSFER_READ_BIT;
    rejects([&]{pool.tryExternal(older->view(),invalid,older->point(),older);},"Read-only producer accepted");
    ensure(older.use_count()==1&&graph.resources().empty()&&graph.tasks().empty(),
           "Invalid publication left a resource or pinned its lease");
    auto previous=acquire(pool,older).value();
    auto repeatedReady=acquire(pool,older).value();
    ensure(repeatedReady.index==previous.index&&repeatedReady.epoch==previous.epoch,
           "Repeated ready input got a new graph root");
    rejects([&]{pool.external(older->view(),older->origin,older);},
            "An import without a signal reused a signaled version");
    ensure(older.use_count()==2&&graph.resources().size()==1&&graph.tasks().empty(),
           "Repeated import duplicated the lease or changed the accepted input");
    const auto saved=consume(pipeline,pool,output,graph,previous);
    std::weak_ptr<Packet> old=older;
    older.reset();
    fallback.submit(pool);
    ensure(!old.expired(),"Prior publication returned before retirement");
    fallback.finish(pool,0);
    verify(pool,saved,11);
    ensure(old.expired(),"Prior publication not released");

    writer.graph.reset();
    // Also cover a producer submitted on the same queue but held by an
    // unsignaled dependency. The CPU must decline it without waiting. An
    // actual submission behind it would still respect queue dependencies.
    auto& g=first.graph;
    try{
        enqueue(provider,writer,next,22,producerGate.handle);
        pool.begin(g,1);
        ensure(!provider.retire(0),"Gated producer fence retired");
        ensure(!acquire(pool,next),"Gated producer was consumed");
        verify(pool,saved,11); // Previous output remains readable in slot zero.
        ensure(next.use_count()==1&&g.resources().empty()&&g.tasks().empty(),"Gated producer changed the graph");
        pool.cancel();
    }catch(...){producerGate.signal();throw;}
    producerGate.signal();
    finishProducer(provider,writer,next);
    pool.begin(g,0);
    auto attempt=acquire(pool,next).value();
    ensure(acquire(pool,next)->index==attempt.index&&next.use_count()==2,
           "Duplicate owner held an extra pin before cancel");
    pool.fill(attempt,33);
    rejects([&]{g.compile();},"Overwrite of immutable input");
    pool.cancel();
    ensure(next.use_count()==1&&g.resources().empty()&&g.tasks().empty(),"Canceled publication retained");
    pool.begin(g,0);
    auto input=acquire(pool,next).value();
    const auto& tag=g.resource(input).producer;
    ensure(tag.version==2&&tag.origin==91&&tag.generation==3,"Lost publication identity");
    const auto left=consume(pipeline,pool,output,g,input);
    std::weak_ptr<Packet> retirement=next;
    ReadTicket right{};
    try{
        first.submit(pool,hold.handle);
        pool.begin(second.graph,1);
        auto repeated=acquire(pool,next).value();
        ensure(repeated.epoch!=input.epoch&&acquire(pool,next)->index==repeated.index&&
               second.graph.resources().size()==1&&next.use_count()==3,
               "Concurrent slots did not retain one pin apiece");
        right=consume(pipeline,pool,output,second.graph,repeated);
        second.submit(pool);
        next.reset();
        ensure(!pool.tryRead(left)&&!pool.tryRead(right)&&!retirement.expired(),"Blocked reader released bytes");
    }catch(...){hold.signal();throw;}
    hold.signal();
    second.finish(pool,1);
    ensure(retirement.use_count()==1,"Slots did not release exactly one pin on retirement");
    verify(pool,right,22);
    first.finish(pool,0);
    verify(pool,left,22);
    ensure(retirement.expired(),"External allocation not returned");
    const auto& stats=pool.stats();
    ensure(writer.submissions==2&&fallback.submissions+first.submissions+second.submissions==3&&
           !stats.uploadBytes&&!stats.copiedBytes&&stats.readbackBytes==3*bytes&&
           !provider.stats().readbackBytes&&!provider.stats().uploadBytes,"Unexpected publication work");
    std::printf("versions=2 fallback=1 consumers=3 rejected_pending=16 rejected_submitted=1 shared_slots=2 active_pins=0 uploads=0 verification_bytes=%llu\n",
                stats.readbackBytes);
}

// Measure the optional CPU query together with declaration and cancellation.
// The payload is produced once. No GPU submission occurs in a timed batch.
void measure(Device& device){
    Frame writer(device);
    Resources provider(device,1),pool(device,1);
    auto clock=std::make_shared<QueueGate>(device);
    auto ready=std::make_shared<Packet>(device,clock,1);
    auto pending=std::make_shared<Packet>(device,clock,2);
    enqueue(provider,writer,ready,11);
    finishProducer(provider,writer,ready);
    Graph graph(queue(device));
    constexpr unsigned warm=24,count=384,batch=256;
    constexpr std::array labels{"direct","ready","pending"};
    std::array<std::array<double,count>,3> samples{};
    for(unsigned i=0;i<count+warm;++i){
        for(unsigned order=0;order<3;++order){
            const auto policy=(order+i)%3;
            const auto& packet=policy==2?pending:ready;
            const auto begin=std::chrono::steady_clock::now();
            for(unsigned attempt=0;attempt<batch;++attempt){
                pool.begin(graph,0);
                std::optional<Id> id;
                if(policy)id=acquire(pool,packet);
                else id=pool.external(packet->view(),packet->origin,packet,"External input");
                if(id.has_value()!=(policy!=2)){
                    auto point=packet->point();
                    uint64_t observed{};
                    STUDIO_VK(vkGetSemaphoreCounterValue(device.dev,point.timeline,&observed));
                    std::fprintf(stderr,"policy=%s iteration=%u attempt=%u present=%u signal=%llu observed=%llu\n",
                                 labels[policy],i,attempt,unsigned(id.has_value()),point.value,observed);
                    throw std::runtime_error("Wrong ready state in publication timing");
                }
                pool.cancel();
            }
            const auto end=std::chrono::steady_clock::now();
            if(i>=warm)samples[policy][i-warm]=std::chrono::duration<double,std::nano>(end-begin).count()/batch;
        }
    }
    ensure(ready.use_count()==1&&pending.use_count()==1&&writer.submissions==1,"Unexpected pin or producer work");
    for(unsigned mode=0;mode<3;++mode){
        auto& row=samples[mode];
        std::ranges::sort(row);
        std::printf("publication=%s calls=%u p50_ns=%.3f p95_ns=%.3f p99_ns=%.3f worst_ns=%.3f\n",
                    labels[mode],count*batch,row[count/2],row[(count*95+99)/100-1],row[(count*99+99)/100-1],row.back());
    }
}
} // namespace

int main(int argc,char** argv)try{
    const bool profile=argc==2&&std::string_view(argv[1])=="--measure";
    studio::ensure(profile||argc==1,"Expected --measure");
    studio::Device device;
    device.init({},!profile,UINT32_MAX,14);
    if(profile)measure(device);
    else run(device);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"External buffer validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
