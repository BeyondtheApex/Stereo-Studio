#include "gpu/compute/Pipeline.hpp"
#include "../TestFrame.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <string_view>
#include <cstring>
#include <optional>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using namespace studio::gpu::test;
using U=uint32_t;
constexpr U accumulateCode[]{
#include "test_compute_accumulate.inc"
};
constexpr U extractCode[]{
#include "test_compute_extract.inc"
};
constexpr VkFormat fmt=VK_FORMAT_R32_UINT;
constexpr VkImageUsageFlags imageFlags=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|
    VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkBufferUsageFlags storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr VkBufferUsageFlags bufferFlags=storage|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr std::array writes{Use::StorageRead,Use::StorageUpdate,Use::StorageWrite};
constexpr std::array reads{Use::StorageRead,Use::StorageWrite};
constexpr std::array imagePorts{StorageImage{1,fmt,VK_IMAGE_VIEW_TYPE_2D_ARRAY},StorageImage{2,fmt}};
constexpr std::array readPorts{StorageImage{0,fmt}};
constexpr U sentinel=0x22ccaa44;

Binding slice(Id id,Use access,U mip,U start,U count){
    return {id,access,0,VK_WHOLE_SIZE,{VK_IMAGE_ASPECT_COLOR_BIT,mip,1,start,count}};
}
template<size_t N>std::array<U,N> read(Resources& owner,ReadTicket ticket){
    auto bytes=owner.read(ticket);
    std::array<U,N> result;
    ensure(bytes.size()==sizeof(result),"Storage image readback size");
    std::memcpy(result.data(),bytes.data(),bytes.size());
    return result;
}
struct Change {
    U source,word,layer,rawOffset,gx;
    bool extractCopy;
    U expectedWrites,expectedReadWrites;
};
constexpr Change cases[]{
    {0,0,0,4,2,false,0,0},
    {0,0,0,4,2,false,0,0},
    {1,0,1,8,2,false,2,2},
    {1,0,1,8,0,true, 0,1},
    {0,1,1,8,3,true, 1,0},
    {0,0,1,4,2,true, 1,1},
    // Keep the numeric handle and shape. A new producer world and a later
    // owner generation must each refresh the descriptor. New data alone must not.
    {0,0,1,4,2,true, 1,0},
    {0,0,1,4,2,true, 1,0},
    {0,0,1,4,2,true, 0,0},
    {0,0,1,4,2,true, 1,0}
};
void run(Device& d){
    Frame frame(d);auto& g=frame.graph;
    Resources p(d,2);
    const auto& limits=d.props.limits;
    const auto stride=std::max<VkDeviceSize>(4,limits.minStorageBufferOffsetAlignment);
    const Module first{accumulateCode,"accumulate",{4,4,1},writes,0,imagePorts};
    const Module second{extractCode,"extract",{4,4,1},reads,0,readPorts};
    auto limited=limits;limited.maxDescriptorSetStorageImages=1;
    rejects([&]{Pipeline broken(d.dev,limited,first);},"Storage image count cap");
    auto duplicate=imagePorts;duplicate[1].binding=duplicate[0].binding;
    auto invalid=first;invalid.images=duplicate;
    rejects([&]{Pipeline broken(d.dev,limits,invalid);},"Duplicate image port");
    Pipeline accumulate(d.dev,limits,first),extract(d.dev,limits,second);
    IndirectValidator validator(d.dev,limits);
    auto layers=p.image({16,8},fmt,imageFlags,4,2);
    auto output=p.image({8,4},fmt,imageFlags);
    auto wrong=p.image({8,4},VK_FORMAT_R8G8B8A8_UNORM,imageFlags);
    auto words=p.buffer(32*4,bufferFlags);
    // Guard reads this as storage. Only the validated commands use INDIRECT.
    auto raw=p.buffer(32,storage|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    auto checked=p.buffer(16,bufferFlags|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    std::array<std::shared_ptr<Buffer>,2> sources;
    for(auto& source:sources)source=std::make_shared<Buffer>(d.buffer(stride*2,storage,true));
    std::optional<Dispatch> writer,reader;
    uint32_t updates=0;
    Synchronization total{};
    for(size_t i=0;i<std::size(cases);++i){
        const auto test=cases[i];
        g.reset();p.begin(g,0);
        auto input=sources[test.source];
        U increment=uint32_t(i+11);
        input->write(&increment,4,size_t(test.word*stride));
        const uint64_t world=i<6?15:16,generation=i<7?3:4;
        // Simulate an allocator recycling the exact same handle at step 9.
        auto id=p.external({input->handle,0,input->bytes,input->usage,{},input->identity+uint64_t(i==9)},
            {queue(d),{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},i+1,world,generation},
            input,"Borrowed input");
        auto array=p.bind(layers),copy=p.bind(output),result=p.bind(words);
        auto rawId=p.bind(raw),guard=p.bind(checked);
        VkClearColorValue clear{};clear.uint32[0]=uint32_t(1000+100*i);
        p.clearColor(array,clear);
        p.fill(result,sentinel);
        const std::array command{test.gx,1u,1u};
        p.upload(rawId,std::as_bytes(std::span(command)),test.rawOffset);
        std::array inputFields{Binding{id,Use::StorageRead,stride*test.word,4},
            slice(array,Use::StorageUpdate,1,test.layer,2),Binding{copy,Use::StorageWrite}};
        std::array outputFields{test.extractCopy?Binding{copy,Use::StorageRead}:
            slice(array,Use::StorageRead,1,test.layer+1,1),Binding{result,Use::StorageWrite},
            Binding{rawId,Use::Indirect,test.rawOffset,12},Binding{guard,Use::StorageWrite}};
        constexpr Groups grid{2,1,2},ceiling{2,1,1};
        if(!writer){
            rejects([&]{Dispatch invalid(accumulate,g,inputFields,{},grid);},"Image dispatch without owner");
            auto bad=inputFields;bad[2]={p.bind(wrong),Use::StorageWrite};
            rejects([&]{Dispatch invalid(accumulate,g,bad,{},grid,&p);},"Storage format mismatch");
            bad=inputFields;bad[2]=slice(array,Use::StorageWrite,0,0,2);
            rejects([&]{Dispatch invalid(accumulate,g,bad,{},grid,&p);},"Layer range on single-layer view");
            bad=inputFields;bad[1]={array,Use::StorageUpdate};
            rejects([&]{Dispatch invalid(accumulate,g,bad,{},grid,&p);},"Multi-mip storage view");
            writer.emplace(accumulate,g,inputFields,std::span<const U>{},grid,&p);
            reader.emplace(extract,g,std::span(outputFields).first(2),std::span<const U>{},
                           validator,outputFields[2],outputFields[3],ceiling,&p);
        }
        if(i==6||i==7||i==9)rejects([&]{writer->add(g,"Recycled handle",inputFields);},
                              "Implicit producer replacement");
        if(i==2){
            auto invalid=outputFields;
            invalid[1]={guard,Use::StorageWrite};
            rejects([&]{reader->rebind(g,invalid,p);},"Updated guard aliases its output");
            rejects([&]{writer->add(g,"Stale input",inputFields);},"Implicit physical rebind");
        }
        const auto w=writer->rebind(g,inputFields,p);
        const auto r=reader->rebind(g,outputFields,p);
        ensure(w==test.expectedWrites&&r==test.expectedReadWrites,"Descriptor update count");
        updates+=w+r;
        writer->add(g,"Accumulate");
        rejects([&]{writer->rebind(g,inputFields,p);},"Overwriting a scheduled descriptor");
        reader->add(g,"Extract");
        auto packed=p.readImage({array,1}),base=p.readImage({array,0,0,1}),single=p.readImage({copy});
        auto exported=p.readback(result),check=p.readback(guard);
        frame.submit(p);
        const auto observed=g.synchronization();
        const auto& recorded=g.stats();
        ensure(observed.batches==recorded.batches&&observed.buffers==recorded.bufferBarriers&&
               observed.images==recorded.imageBarriers&&!observed.unclassified,"Unexpected sync batch");
        total.batches+=observed.batches;total.buffers+=observed.buffers;total.images+=observed.images;
        total.readAfterWrite+=observed.readAfterWrite;total.writeAfterRead+=observed.writeAfterRead;
        total.writeAfterWrite+=observed.writeAfterWrite;total.layoutChanges+=observed.layoutChanges;
        total.layoutOnly+=observed.layoutOnly;
        rejects([&]{writer->rebind(g,inputFields,p);},"Overwriting an in-flight descriptor");
        frame.finish(p,0);
        auto field=read<128>(p,packed),untouched=read<128>(p,base);
        auto layer=read<32>(p,single),values=read<32>(p,exported);
        const auto accounting=read<4>(p,check);
        ensure(accounting[0]==(test.gx>2?0:test.gx)&&accounting[3]==(test.gx>2?1:0),"Invalid indirect result");
        for(size_t k=0;k<field.size();++k){
            auto lane=k/32;
            U expected=clear.uint32[0];
            if(lane>=test.layer&&lane<test.layer+2)
                expected+=increment+U(k-test.layer*32);
            ensure(field[k]==expected&&untouched[k]==clear.uint32[0],"Mip/layer access crossed its boundary");
        }
        for(U k=0;k<32;++k){
            auto expected=clear.uint32[0]+increment+k;
            ensure(layer[k]==expected+7,"Incorrect 2D storage result");
            auto value=test.gx==2?expected+(test.extractCopy?7:32):sentinel;
            ensure(values[k]==value,"Invalid checked image-to-buffer output");
        }
        if(i==0){
            Graph other(queue(d));p.begin(other,1);
            rejects([&]{writer->rebind(other,inputFields,p);},"Foreign slot accepted");
            p.cancel();
        }
    }
    ensure(frame.submissions==std::size(cases),"Extra submission in storage image graph");
    std::printf("sync submissions=%u batches=%u buffers=%u images=%u raw=%u war=%u waw=%u layout=%u layout_only=%u\n",
                frame.submissions,total.batches,total.buffers,total.images,total.readAfterWrite,total.writeAfterRead,
                total.writeAfterWrite,total.layoutChanges,total.layoutOnly);
    ensure(updates==11,"Unexpected descriptor writes for ten frame sequence");
    std::printf("storage frames=%zu descriptor_updates=%u views=%llu\n",std::size(cases),updates,p.stats().views);
    g.reset();
}
// Time descriptor admission separately from queue work. Rebind only after
// slot retirement. Submit the last candidate and consume its actual texels.
void costs(Device& d){
    using Clock=std::chrono::steady_clock;
    constexpr U samples=48,warmup=8,iterations=2048;
    Frame frame(d);auto& g=frame.graph;
    Resources p(d,1);
    auto layers=p.image({16,8},fmt,imageFlags,4,2);
    auto out=p.image({8,4},fmt,imageFlags);
    std::array<std::shared_ptr<Buffer>,2> sources;
    for(U i=0;i<2;++i){
        auto& src=sources[i];src=std::make_shared<Buffer>(d.buffer(4,storage,true));
        U word=100+i;
        src->write(&word,sizeof(word));
    }
    Pipeline kernel(d.dev,d.props.limits,Module{accumulateCode,"accumulate",{4,4,1},writes,0,imagePorts});
    std::optional<Dispatch> node;
    std::array<std::array<double,samples>,4> times{};
    std::array<uint64_t,4> writesPerCase{};
    for(U trial=0;trial<warmup+samples;++trial)for(U n=0;n<4;++n){
        auto mode=(n+trial)%4;
        g.reset();p.begin(g,0);
        std::array<Id,2> input;
        for(U i=0;i<input.size();++i){
            auto& src=sources[i];
            input[i]=p.external({src->handle,0,src->bytes,src->usage,{},src->identity},
                {queue(d),{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},trial+1,11,12},
                src,"Input word");
        }
        auto array=p.bind(layers),copy=p.bind(out);
        p.clearColor(array);
        std::array fields{Binding{input[0],Use::StorageRead},slice(array,Use::StorageUpdate,1,0,2),
                          Binding{copy,Use::StorageWrite}};
        if(!node)node.emplace(kernel,g,fields,std::span<const U>{},Groups{2,1,2},&p);
        // Prepare both image views before measuring.
        fields[1]=slice(array,Use::StorageUpdate,1,1,2);
        node->rebind(g,fields,p);
        fields[1]=slice(array,Use::StorageUpdate,1,0,2);
        node->rebind(g,fields,p);
        auto start=Clock::now();
        U updated=0;
        for(U k=0;k<iterations;++k){
            auto toggle=1u-(k&1u);
            fields[0].resource=input[toggle&(mode&1u)];
            fields[1].subresources.baseArrayLayer=toggle&(mode>>1);
            updated+=node->rebind(g,fields,p);
        }
        auto elapsed=std::chrono::duration<double,std::nano>(Clock::now()-start).count()/iterations;
        ensure(updated==((mode&1u)+(mode>>1))*iterations,"Unexpected descriptor churn");
        if(trial>=warmup){
            times[mode][trial-warmup]=elapsed;
            writesPerCase[mode]+=updated;
        }
        node->add(g,"Consume last binding");
        auto check=p.readImage({copy});
        frame.submit(p);frame.finish(p,0);
        auto words=read<32>(p,check);
        for(U i=0;i<32;++i)ensure(words[i]==107+i,"Rebound descriptor produced incorrect data");
    }
    for(U mode=0;mode<times.size();++mode){
        auto& data=times[mode];std::ranges::sort(data);
        std::printf("rebind case=%s calls=%u writes=%llu median_ns=%.2f p95_ns=%.2f max_ns=%.2f\n",
                    std::array{"stable","buffer","image","both"}[mode],samples*iterations,writesPerCase[mode],
                    .5*(data[23]+data[24]),data[45],data.back());
    }
    std::printf("rebind verified=%u graph_hits=%llu pool_allocations=%llu views=%llu\n",
                (warmup+samples)*4,g.stats().cacheHits,p.stats().allocations,p.stats().views);
    g.reset();
}
}
int main(int argc,char** argv){
    try{
        studio::Device d;
        const bool timing=argc==2&&std::string_view(argv[1])=="--timing";
        studio::ensure(timing||argc==1,"Expected no arguments or --timing");
        d.init({},!timing,UINT32_MAX,14);
        if(timing)costs(d);else run(d);
        d.destroy();
        studio::ensure(!d.validationErrors&&!d.validationWarnings,"Storage image validation failure");
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"Storage images: %s\n",e.what());return 1;}
}
