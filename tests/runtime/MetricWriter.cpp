#include "runtime/Metrics.hpp"
#include <future>
#include <iostream>
#include <semaphore>

namespace {
using namespace studio;
using namespace std::chrono_literals;

// Leave formatting stuck on a packet while the presentation owner reuses its
// frame profile, publishes the remaining packets and overflows the bounded queue.
void pressure(){
    std::promise<void> entered,release;
    FrameCost original;
    auto labels=std::make_shared<const jobs::FrameProfile::Labels>(jobs::FrameProfile::Labels{"input"});
    original.jobs.schema=labels;
    original.jobs.nodes.resize(1);
    const auto owner=std::this_thread::get_id();
    size_t rows=0;
    bool stuck=false;
    MetricWriter writer(4,1,0,[&](const MetricWriter::Sample& packet){
        ensure(owner!=std::this_thread::get_id(),"CSV used the presentation thread");
        if(!rows){
            entered.set_value();
            stuck=release.get_future().wait_for(3s)!=std::future_status::ready;
        }
        const auto& sample=packet.cpu;
        ensure(sample.costs&&sample.costs==&packet.detail&&sample.costs!=&original&&sample.frame==rows&&
               sample.costs->jobs.schema==labels&&sample.costs->jobs.nodes.at(0).busy==int64_t(rows+1)&&
               packet.gpu.frame==rows&&packet.retired==int64_t(300+rows),"Reused or reordered a pending packet");
        ++rows;
    });
    for(size_t i=0;i<writer.capacity()+17;++i){
        Measure m;m.costs=&original;m.frame=i;
        RenderTiming gpu;gpu.frame=i;
        original.jobs.nodes.front().busy=int64_t(i+1);
        writer.record(m,gpu,{},300+i);
        if(!i)ensure(entered.get_future().wait_for(3s)==std::future_status::ready,"No diagnostic worker");
    }
    original.jobs.nodes.clear();
    original.jobs.schema.reset();
    release.set_value();
    bool lost=false;
    try{writer.finish();}
    catch(const std::runtime_error& e){lost=std::string_view(e.what()).find("missing 17 rows")!=std::string_view::npos;}
    ensure(!stuck&&lost&&writer.missing()==17&&rows==writer.capacity(),"Silent loss or frame blocked on I/O");
}

void wrap(){
    std::binary_semaphore consumed(0);
    size_t rows=0;
    MetricWriter writer(4,0,0,[&](const MetricWriter::Sample& packet){
        ensure(!packet.cpu.costs&&packet.cpu.frame==rows++,"Changed row order after ring wrap");
        consumed.release();
    });
    for(size_t i=0;i<5000;++i){
        Measure m;m.frame=i;
        writer.record(m,{},{},0);
        ensure(consumed.try_acquire_for(3s),"Lost writer wakeup");
    }
    writer.finish();
    ensure(rows==5000&&!writer.missing(),"Incomplete drain");
}

void failure(){
    bool failed=false;
    MetricWriter writer(2,0,0,[](const auto&){throw std::domain_error("sink");});
    writer.record({},{},{},0);
    try{writer.finish();}
    catch(const std::domain_error& e){failed=std::string_view(e.what())=="sink";}
    ensure(failed,"Writer failure disappeared");
}
}

int main()try{
    pressure();wrap();failure();
    std::cout<<"PASS bounded writer and error propagation\n";
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
