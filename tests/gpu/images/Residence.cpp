#include "gpu/Device.hpp"
#include "gpu/graph/Commands.hpp"
#include "renderer/TextureStream.hpp"
#include <array>
#include <cstdio>
#include <cstring>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::render;
void reject(auto fn){
    try{fn();}catch(const std::exception&){return;}
    throw std::runtime_error("Unexpected mip admission");
}
std::vector<std::byte> pixels(uint32_t first){
    std::vector<std::byte> data;
    for(uint32_t i=first;i<8;i++)data.insert(data.end(),4*(128>>i)*(128>>i),std::byte(i+1));
    return data;
}
void exercise(Device& d,const Plan& plan){
    TextureStream measure(d,plan,"page",1);
    const auto full=measure.required(),tail=measure.required(3);
    const auto budget=full+tail;
    auto high=pixels(0),low=pixels(3);
    ensure(measure.bytes()==87380&&measure.bytes(3)==1364&&measure.bytes(7)==4,"Wrong mip suffix");
    reject([&]{measure.bytes(8);});
    reject([&]{measure.required(UINT32_MAX);});
    TextureStream stream(d,plan,"page",3,budget),small(d,plan,"page",1,full-1);
    Commands commands(d,d.graphQueue(),3);
    Executor reader(d,plan,2);
    auto& graph=commands.graph();
    const auto initial=d.latest();
    ensure(commands.begin(0),"Initial slot");
    reject([&]{stream.record(graph,1,high,3);});
    reject([&]{small.record(graph,1,high);});
    ensure(!small.costs().allocatedBytes&&d.latest()==initial,"Over-budget upload mutated device");
    ensure(stream.record(graph,1,high),"Full upload");
    auto point=commands.commit("fine");
    auto fine=stream.publish(point);
    const auto id=fine.producer.generation;
    auto old=reader.execute(0,{&fine,1}).value();

    ensure(commands.begin(1)&&stream.record(graph,2,low,3),"Tail upload");
    auto tailPoint=commands.commit("coarse");
    auto coarse=stream.publish(tailPoint);
    const auto both=stream.costs();
    ensure(coarse.sample.firstMip==3&&coarse.sample.mips==5&&coarse.sample.extent.width==16&&
        coarse.producer.generation!=id&&coarse.producer.origin==fine.producer.origin&&
        coarse.select==Select::Submitted&&both.allocatedBytes<=budget,"Resident metadata");
    {
        auto bad=coarse;
        bad.sample.firstMip=0;
        reject([&]{reader.inputReady(bad);});
        bad.sample.firstMip=8;
        reject([&]{reader.inputReady(bad);});
        bad.sample.firstMip=3;bad.sample.mips=4;
        reject([&]{reader.inputReady(bad);});
    }
    auto next=reader.execute(1,{&coarse,1}).value();
    fine={};
    ensure(commands.begin(2),"Replacement slot");
    reject([&]{stream.record(graph,2,high);});
    ensure(!stream.reclaim()&&!stream.record(graph,3,high)&&stream.costs().allocatedBytes==both.allocatedBytes,
        "Reused a retained mip page");
    STUDIO_VK(d.wait(next.point,10'000'000'000ull));
    ensure(!stream.reclaim(),"Reader lease released before slot retirement");
    auto check=[&](Receipt receipt,uint32_t base){
        auto bytes=reader.read(receipt,0).value();
        std::array<uint32_t,4> expected{128u>>base,128u>>base,8-base,(base+1)*256+8};
        ensure(bytes.size()==sizeof(expected)&&!std::memcmp(bytes.data(),expected.data(),bytes.size()),
            "Unexpected mip readback");
    };
    check(old,0);
    auto released=stream.reclaim();
    ensure(released&&stream.costs().allocatedBytes+released==both.allocatedBytes&&
        stream.costs().peakBytes==both.allocatedBytes,"No mip memory reduction");
    check(next,3);
    ensure(stream.record(graph,3,high),"Reclaimed page unavailable");
    reject([&]{stream.reclaim();});
    stream.cancel(graph);
    commands.cancel();
    ensure(stream.costs().uploadBytes==high.size()+low.size()&&d.latest()==next.point.value,
        "Canceled mip upgrade was published");
    ensure(commands.begin(2)&&stream.record(graph,3,high),"Retry upgrade");
    auto final=stream.publish(commands.commit("restore"));
    ensure(final.producer.generation>coarse.producer.generation&&final.producer.version==3,
        "Recreated page reused expired identity");
    auto receipt=reader.execute(0,{&final,1}).value();
    STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
    check(receipt,0);
    const auto costs=stream.costs();
    ensure(costs.allocatedBytes<=budget&&costs.peakBytes<=budget&&costs.uploadBytes==176124&&costs.reuses,
        "Mip lifetime costs");
    std::printf("mips=8 first=0,3,0 bytes=%llu released=%llu budget=%llu peak=%llu reuses=%llu\n",
        costs.uploadBytes,released,budget,costs.peakBytes,costs.reuses);
}
}

int main(int argc,char** argv)try{
    ensure(argc==2,"Expected residency plan");
    auto plan=Plan::load(argv[1]);
    Device d;
    d.init({},true,UINT32_MAX,14);
    exercise(d,plan);
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Mip validation diagnostics");
    return 0;
}catch(const std::exception& e){std::fprintf(stderr,"Residence: %s\n",e.what());return 1;}
