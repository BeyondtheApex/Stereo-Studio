// These endpoints share no device, allocator, loader, queue or CPU payload.
#include "ExternalWriter.hpp"
#include "contracts/generated/Native.hpp"
#include "TestFrame.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "gpu/graph/Publications.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using namespace studio::gpu::test;
using interop::SharedBuffer;
constexpr uint32_t rounds=48, count=1024;
constexpr uint32_t shader[]{
#include "test_compute_consume.inc"
};
constexpr std::array access{Use::StorageRead,Use::StorageWrite};
constexpr uint32_t words[]{count,count,0x3a44e17du,1013904223u};
using Packet=std::array<uint32_t,count+2>;
uint32_t raw(uint32_t version,uint32_t i){return version*0x5c51075u+i*0x54171u;}

void publish(Device& device){
    ExternalWriter writer(device,sizeof(Packet));
    {
        auto handles=writer.link->exportHandles();
        std::cout<<"OFFER "<<nlohmann::json(writer.link->description()).dump()<<"\nHANDLES";
        for(auto handle:handles.values)std::cout<<' '<<uintptr_t(handle);
        std::cout<<std::endl;
        std::string ack;
        ensure((std::cin>>ack)&&ack=="inherited","Handle handoff failed");
    }
    Packet packet{count,count};
    for(uint32_t version=1;version<=rounds;++version){
        for(uint32_t i=0;i<count;++i)packet[i+2]=raw(version,i);
        writer.send(std::as_bytes(std::span(packet)),version);
        // Bound the test if the reader fails. Never enqueue a speculative
        // wait for an unsignaled peer that might no longer be alive.
        if(version!=rounds)STUDIO_VK(writer.link->returned(version).wait(device.dev,15'000'000'000));
    }
    writer.finish(); // The last version outlives this process.
    std::cout<<"published="<<rounds<<" recycled="<<rounds-1<<std::endl;
}

// The broker copies opaque metadata and NT references, never frame data.
// Each publication writes a sentinel on both sides of the selected row.
void records(Device& device){
    constexpr uint32_t recordWords=4,rows=3;
    using Values=std::array<uint32_t,recordWords*rows>;
    ExternalWriter writer(device,sizeof(Values));
    {
        auto handles=writer.link->exportHandles();
        const auto info=studio::native::pack(writer.link->description());
        constexpr char hex[]="0123456789abcdef";
        std::cout<<"INFO ";
        for(auto b:std::as_bytes(std::span{&info,1})){
            auto n=std::to_integer<unsigned>(b);
            std::cout<<hex[n>>4]<<hex[n&15];
        }
        std::cout<<"\nHANDLES";
        for(auto handle:handles.values)std::cout<<' '<<uintptr_t(handle);
        std::cout<<std::endl;
        std::string ack;
        ensure((std::cin>>ack)&&ack=="inherited","Invalid handle handoff");
    }
    uint32_t next{},value{},row{},last{};
    while((std::cin>>next>>value>>row>>last)&&next){
        ensure(row<rows,"Invalid record index");
        Values data;
        data.fill(0x7fffffffu);
        auto i=row*recordWords;
        data[i]=1;data[i+1]=value;data[i+2]=next;data[i+3]=next;
        writer.send(std::as_bytes(std::span(data)),next);
        writer.finish();
        std::cout<<"READY "<<next<<std::endl;
        if(last)return;
        STUDIO_VK(writer.link->returned(next).wait(device.dev,15'000'000'000));
        std::cout<<"RETURNED "<<next<<std::endl;
    }
}

void receive(Device& device){
    interop::Handles handles;
    std::string offer;
    std::cin>>offer;
    for(auto& handle:handles.values){
        uintptr_t bits{};
        ensure((std::cin>>bits)&&bits,"Missing inherited handle");
        handle=reinterpret_cast<void*>(bits);
    }
    auto info=nlohmann::json::parse(offer).get<wire::SharedBufferInfo>();
    ensure(info.capacityBytes==sizeof(Packet),"Packet size mismatch");
    auto link=SharedBuffer::receive(device,info,std::move(handles));
    Pipeline pipeline(device.dev,device.props.limits,Module{shader,"consume",{64,1,1},access,sizeof(words)});
    Resources pool(device,1);
    auto output=pool.buffer(count*4,VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Publications catalog;
    const auto values=catalog.declare("process.values","packet.u32",4);
    const auto input=catalog.resolve("process.values","packet.u32");
    std::optional<Dispatch> dispatch;
    Frame frame(device);
    auto& g=frame.graph;
    for(uint32_t version=1;version<=rounds;++version){
        if(version==rounds){
            std::string ack;
            ensure((std::cin>>ack)&&ack=="exited","Missing process exit confirmation");
        }
        g.reset();pool.begin(g,0);
        const resources::Version stamp{1,2,version};
        const auto source=link->publish(stamp,version);
        const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(8);
        std::optional<Id> ref;
        while(!(ref=pool.tryExternal(link->view(),source,source.ready,link))){
            ensure(g.resources().empty()&&std::chrono::steady_clock::now()<limit,"Producer stopped");
            std::this_thread::yield();
        }
        catalog.publish(g,values,{*ref,stamp,{8,4,count}});
        const auto& selected=catalog.read(g,input);
        const std::array ports{Binding{selected.id,Use::StorageRead},Binding{pool.bind(output),Use::StorageWrite}};
        if(!dispatch)dispatch.emplace(pipeline,g,ports,words,Groups{count/64,1,1},&pool);
        else ensure(!dispatch->rebind(g,ports,pool),"Unnecessary descriptor change");
        dispatch->add(g,"External GPU consumer");
        auto ticket=pool.readback(ports[1].resource);
        frame.submit(pool);frame.finish(pool,0);
        const auto bytes=pool.read(ticket);
        ensure(bytes.size()==count*4&&g.dependencies().size()==1&&g.returns().size()==1&&
               g.synchronization().acquires==1&&g.synchronization().releases==1&&
               link->returned(version).query(device.dev)==VK_SUCCESS,"Transfer protocol mismatch");
        for(uint32_t i=0;i<count;++i){
            uint32_t result;
            std::memcpy(&result,bytes.data()+4*i,4);
            ensure(result==((raw(version,i)^words[2])*1664525u)+words[3],"Stale or incorrect GPU result");
        }
    }
    auto& stats=pool.stats();
    ensure(g.stats().cacheHits==rounds-1&&!stats.copiedBytes&&!stats.uploadBytes&&
           stats.readbackBytes==rounds*count*4,"Unexpected graph rebuild, upload, copy or readback");
    std::cout<<"consumed="<<rounds<<" checked_words="<<rounds*count<<" upload=0 copy=0 result_readback="
             <<stats.readbackBytes<<" cache_hits="<<g.stats().cacheHits<<" after_exit=1"<<std::endl;
}
}
int main(int argc,char** argv)try{
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    const bool supported=SharedBuffer::supported(device);
    if(supported){
        ensure(argc==2,"Expected one endpoint role");
        if(std::string_view(argv[1])=="--publish")publish(device);
        else if(std::string_view(argv[1])=="--receive")receive(device);
        else if(std::string_view(argv[1])=="--records")records(device);
        else throw std::invalid_argument("Unknown endpoint");
    }
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Validation diagnostics during exchange");
    return supported?0:77;
}catch(const std::exception& e){
    std::cerr<<"Process exchange: "<<e.what()<<std::endl;
    return 1;
}
