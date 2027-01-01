#include "gpu/compute/Pipeline.hpp"
#include "../TestFrame.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <optional>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using namespace studio::gpu::test;
using U=std::uint32_t;
constexpr U produce[]{
#include "test_compute_produceUnchecked.inc"
};
constexpr U mark[]{
#include "test_compute_markGroups.inc"
};
constexpr std::array access{Use::StorageRead,Use::StorageWrite};
const Module input{produce,"produceUnchecked",{1,1,1},access,16};
const Module output{mark,"markGroups",{1,1,1},access,0};
constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr auto src=VK_BUFFER_USAGE_TRANSFER_SRC_BIT,dst=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr auto indirect=VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
constexpr U count=128,guard=0x3a275f90u;
constexpr Groups cap{4,2,2};
constexpr std::array cases{
    Groups{0,1,1},Groups{1,0,1},Groups{1,1,0},Groups{1,1,1},cap,
    Groups{5,1,1},Groups{1,3,1},Groups{1,1,3},Groups{5,3,3},Groups{2,1,2}
};
bool overflow(Groups g){return g[0]>cap[0]||g[1]>cap[1]||g[2]>cap[2];}
U word(std::span<const std::byte> data,size_t index){
    ensure(index<data.size()/4,"missing readback word");
    U value{};
    std::memcpy(&value,data.data()+4*index,4);
    return value;
}
void verify(std::span<const std::byte> data,Groups groups){
    ensure(data.size()==count*4,"result size changed");
    for(U i=0;i<count;++i){
        const U x=i%8,y=(i/8)%4,z=i/32;
        const bool covered=!overflow(groups)&&x<groups[0]&&y<groups[1]&&z<groups[2];
        ensure(word(data,i)==(covered?0x78450001u+i:guard),"unsafe indirect group executed or valid group lost");
    }
}
void run(Device& device){
    const auto& limits=device.props.limits;
    const VkDeviceSize base=std::max<VkDeviceSize>(64,limits.minStorageBufferOffsetAlignment);
    const VkDeviceSize offset=base+4;
    Pipeline source(device.dev,limits,input),consumer(device.dev,limits,output);
    Resources pool(device,1);
    const auto seed=pool.buffer(4,storage|dst);
    const auto raw=pool.buffer(base+16,storage|dst); // Cannot be used in vkCmdDispatchIndirect.
    const auto safe=pool.buffer(16,storage|indirect|src);
    const auto result=pool.buffer(count*4,storage|dst|src);
    const std::array<U,1> one{1};
    std::optional<Dispatch> command;
    Frame frame(device);
    auto& graph=frame.graph;
    auto begin=[&]{
        graph.reset();
        pool.begin(graph,0);
        auto seedId=pool.bind(seed),rawId=pool.bind(raw),safeId=pool.bind(safe),resultId=pool.bind(result);
        pool.upload(seedId,std::as_bytes(std::span(one)));
        pool.fill(resultId,guard);
        return std::array{Binding{seedId,Use::StorageRead},Binding{resultId,Use::StorageWrite},
                          Binding{rawId,Use::Indirect,offset,12},Binding{safeId,Use::StorageWrite}};
    };
    auto issue=[&](const auto& fields,Groups groups){
        const std::array bindings{fields[0],Binding{fields[2].resource,Use::StorageWrite,base,16}};
        const std::array words{groups[0],groups[1],groups[2],0u};
        Dispatch writer(source,graph,bindings,words,Groups{1,1,1});
        writer.add(graph,"Unchecked GPU source");
        command->add(graph,"Checked GPU work",fields);
    };
    auto status=[&](const auto& fields){return pool.readback(fields[3].resource,4,12);};

    {
        auto fields=begin();
        auto buffers=std::span(fields).first<2>();
        IndirectValidator validator(device.dev,limits);
        auto limited=limits;
        limited.maxComputeWorkGroupCount[0]=3;
        Pipeline restricted(device.dev,limited,output);
        rejects([&]{Dispatch d(restricted,graph,buffers,{},validator,fields[2],fields[3],cap);},
                "Application ceiling exceeded the device limit");
        for(size_t i=0;i<3;++i){
            auto limit=cap;
            limit[i]=0;
            rejects([&]{Dispatch d(consumer,graph,buffers,{},validator,fields[2],fields[3],limit);},
                    "Zero application ceiling accepted");
        }
        command.emplace(consumer,graph,buffers,std::span<const U>{},validator,fields[2],fields[3],cap);
        const std::array<U,2> partial{1,1};
        pool.upload(fields[2].resource,std::as_bytes(std::span(partial)),offset);
        command->add(graph,"Missing Z",fields);
        rejects([&]{graph.compile();},"Uninitialized third axis accepted");
        pool.cancel();
    } // Only the prepared Dispatch retains the validator now.

    U statuses=0,frames=0;
    auto submit=[&]{
        frame.submit(pool);
        frame.finish(pool,0);
        ++frames;
    };
    auto check=[&](ReadTicket ticket,bool fail){
        auto bytes=pool.read(ticket);
        ensure(bytes.size()==4&&word(bytes,0)==U(fail),"unexpected indirect overflow status");
        ++statuses;
    };
    for(bool upload:{false,true})for(auto g:cases){
        auto fields=begin();
        if(upload){
            // The aligned prefix remains undefined. An overbroad graph
            // dependency here would turn a valid input into an error.
            pool.upload(fields[2].resource,std::as_bytes(std::span(g)),offset);
            command->add(graph,"Uploaded unaligned command",fields);
        }else issue(fields,g);
        const auto values=pool.readback(fields[1].resource);
        std::optional<ReadTicket> flag;
        if(upload||g!=cap)flag=status(fields);
        submit();
        verify(pool.read(values),g);
        if(flag)check(*flag,overflow(g));
    }
    for(bool firstIsValid:{false,true}){
        auto fields=begin();
        const Groups invalid{5,1,1};
        issue(fields,firstIsValid?cap:invalid);
        const auto first=status(fields);
        issue(fields,firstIsValid?invalid:cap);
        const auto second=status(fields);
        const auto values=pool.readback(fields[1].resource);
        submit();
        check(first,!firstIsValid);
        check(second,firstIsValid);
        verify(pool.read(values),cap);
    }

    ensure(pool.stats().readbackBytes==frames*count*4+4*statuses,"unexpected count readback");
    std::cout<<"guard_frames="<<frames<<" unchecked_gpu_cases="<<cases.size()
             <<" raw_offset="<<offset<<" statuses="<<statuses<<" status_bytes="<<4*statuses
             <<" argument_readbacks=0 overwritten_pairs=2 barriers="<<graph.stats().bufferBarriers<<'\n';
}
} // namespace

int main()try{
    studio::Device vk;
    vk.init({},true,UINT32_MAX,14);
    run(vk);
    vk.destroy();
    studio::ensure(!vk.validationErrors&&!vk.validationWarnings,"Vulkan diagnostics during indirect validation");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
