// Compare identical resolved batches at the subscription boundary. Direct
// and EnTT signal rows are lower bounds: neither retains a producer packet,
// checks entity lifetime or implements consuming system receipts.
#include "runtime/native/Exchange.hpp"
#include "runtime/entities/Registry.hpp"
#include <entt/signal/sigh.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>

#include "Allocations.hpp"

namespace {
using namespace studio;
using namespace studio::native;
using Clock=std::chrono::steady_clock;
void expect(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
void* STUDIO_CALL create(const StudioStart*){return nullptr;}
void STUDIO_CALL stop(void*){}
struct Reader {
    uint64_t sum{};
    void one(uint32_t value,const StudioMark& mark){
        sum+=uint64_t(value)+mark.target.key+mark.correlation;
    }
    void block(const StudioRows& rows){
        for(size_t i=0;i<rows.count;++i)one(static_cast<const uint32_t*>(rows.data)[i],rows.marks[i]);
    }
};
uint32_t STUDIO_CALL read(void* state,const StudioBatch* args){
    static_cast<Reader*>(state)->block(args->ports[0].read);
    return 1;
}

void study(uint32_t count,uint32_t fanout,bool sparse,bool shortRun){
    entities::Registry registry;
    StudioChannel topic{"trigger","u32",STUDIO_EVENT,4,4,std::max(1u,count),0};
    const StudioAccess trigger{&topic,STUDIO_READ|STUDIO_WATCH};
    const StudioAccess producer{&topic,STUDIO_WRITE};
    std::vector<StudioSystem> systems(fanout+1);
    std::vector<std::string> names(fanout);
    std::vector<const StudioSystem*> specs;
    std::vector<Reader> readers(fanout);
    std::vector<uint32_t> values(count);
    std::vector<StudioMark> marks(count);
    entt::sigh<void(const StudioRows&)> batches;
    entt::sigh<void(uint32_t,const StudioMark&)> events;
    uint64_t expected{};
    for(uint32_t i=0;i<count;++i){
        values[i]=i*33+13;
        marks[i].correlation=i+1;
        if(sparse&&i%8==0)marks[i].target=registry.create("sensor",std::to_string(i));
        expected+=uint64_t(values[i])+marks[i].target.key+marks[i].correlation;
    }
    for(uint32_t i=0;i<fanout;++i){
        names[i]="consumer."+std::to_string(i);
        systems[i]={names[i].c_str(),STUDIO_AFTER,0,0.,1,&trigger,create,stop,read};
        specs.push_back(&systems[i]);
        entt::sink{batches}.connect<&Reader::block>(readers[i]);
        entt::sink{events}.connect<&Reader::one>(readers[i]);
    }
    systems.back()={"source",STUDIO_BEFORE,0,0.,1,&producer,create,stop,read};
    specs.push_back(&systems.back());
    const Catalog plan(specs);
    Exchange bus(plan,registry);
    const StudioRows input{values.data(),marks.data(),nullptr,count,4,1,1};
    const uint32_t steps=shortRun?5:std::clamp(120000u/((fanout+1)*std::max(count,1u)),4u,4096u);
    const uint32_t samples=shortRun?2:21;
    auto run=[&](uint32_t method){
        if(method==0){if(count)for(auto& r:readers)r.block(input);}
        if(method==1){if(count)batches.publish(input);}
        if(method==2)for(uint32_t i=0;i<count;++i)events.publish(values[i],marks[i]);
        if(method>=3){
            if(method==3)expect(bus.post(0,input),"Post failed");
            else{
                auto& writer=bus.prepare(fanout)->write;
                if(writer.capacity&&count){
                    std::memcpy(writer.data,values.data(),count*sizeof(uint32_t));
                    std::memcpy(writer.marks,marks.data(),count*sizeof(StudioMark));
                    writer.count=count;
                }
                expect(bus.commit(fanout),"Invalid producer");
            }
            for(auto id:plan.after)if(bus.changed(id)){
                StudioBatch args{};args.count=1;args.ports=bus.prepare(id);
                expect(systems[id].run(&readers[id],&args)&&bus.commit(id),"Invalid consumer");
            }
            bus.end();
        }
    };
    constexpr std::array labels{"direct","entt_batch","entt_row","world","producer"};
    std::array<size_t,labels.size()> copied{};
    std::array<std::vector<double>,labels.size()> times;
    for(uint32_t i=0;i<labels.size();++i){times[i].reserve(samples);run(i);}
    size_t alloc{};
    for(uint32_t rep=0;rep<samples;++rep)for(uint32_t i=0;i<labels.size();++i){
        auto method=(i+rep)%labels.size();
        const auto before=bus.stats().copiedBytes;
        for(auto& reader:readers)reader.sum=0;
        allocations=&alloc;
        const auto start=Clock::now();
        for(uint32_t n=0;n<steps;++n)run(method);
        const auto end=Clock::now();
        allocations=nullptr;
        copied[method]+=bus.stats().copiedBytes-before;
        for(auto& reader:readers)expect(reader.sum==expected*steps,"Observer checksum mismatch");
        times[method].push_back(std::chrono::duration<double,std::nano>(end-start).count()/steps);
    }
    expect(alloc==0,"Allocation after warmup");
    for(auto& n:copied)n/=steps*samples;
    expect(!copied[4],"Module producer copied its batch");
    expect(copied[3]==(fanout?uint64_t(count)*(sizeof(StudioMark)+4):0),"Unexpected copy count");
    for(size_t i=0;i<times.size();++i){
        auto& ns=times[i];
        std::ranges::sort(ns);
        std::printf("%u,%u,%u,%s,%u,%u,%.3f,%.3f,%zu,%llu,%llu,%llu\n",
                    count,fanout,sparse,labels[i],steps,samples,ns[ns.size()/2],ns[ns.size()*95/100],
                    alloc,copied[i],i>=3?bus.stats().reservedBytes:0,expected);
    }
}
}
int main(int argc,char** argv)try{
    bool quick=argc==2&&std::string_view(argv[1])=="--check";
    std::puts("rows,consumers,sparse,method,steps,samples,median_ns,p95_ns,allocations,copied_bytes,payload_budget,checksum");
    for(bool sparse:{false,true})for(unsigned n:{0u,1u,64u,1024u,4096u})for(unsigned readers:{0u,1u,8u,32u})
        study(n,readers,sparse,quick);
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Costs: %s\n",e.what());
    return 1;
}
