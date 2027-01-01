#include "Timer.hpp"
#include "../TestFrame.hpp"
#include "gpu/graph/Transfers.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <map>
#include <optional>
#include <type_traits>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using Clock=std::chrono::steady_clock;
using U=std::uint32_t;
using Words=std::array<U,4>;
constexpr U produceCode[]{
#include "test_compute_produce.inc"
};
constexpr U consumeCode[]{
#include "test_compute_consume.inc"
};
constexpr U gridCode[]{
#include "test_compute_grid.inc"
};
constexpr std::array access{Use::StorageRead,Use::StorageWrite};
const Module producer{produceCode,"produce",{1,1,1},access,sizeof(Words)};
const Module consumer{consumeCode,"consume",{64,1,1},access,sizeof(Words)};
constexpr U width=64,guard=0x527de4a9u;
constexpr VkBufferUsageFlags storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr auto arguments=storage|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
constexpr auto src=VK_BUFFER_USAGE_TRANSFER_SRC_BIT,dst=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr auto output=storage|src|dst;
U rejected{};
template<class F> void reject(F op,std::string_view why){
    try{op();}
    catch(const std::exception& e){
        if(std::string_view(e.what()).find(why)!=std::string_view::npos){++rejected;return;}
        throw;
    }
    throw std::runtime_error(std::string("accepted invalid dispatch: ")+std::string(why));
}
double elapsed(Clock::time_point start){
    return std::chrono::duration<double,std::micro>(Clock::now()-start).count();
}

using studio::gpu::test::Timer;

struct Sample {
    double graphUs{},recordUs{},submitAndWaitUs{},gpuUs{};
    U barriers{};
};
struct Views {
    std::array<Binding,2> generate;
    std::array<Binding,4> consume;
    Id host;
    auto descriptors()const{return std::span(consume).first<2>();}
};
struct Fixture {
    Device& vk;
    const Pipeline& generate;
    const Pipeline& consume;
    const IndirectValidator& validator;
    U capacity;
    VkDeviceSize pad,bytes;
    Buffer request,command,result,host,safe;
    std::vector<U> data;
    Words params;
    Timer timer;
    Graph graph;
    std::optional<Dispatch> writer,indirect;
    std::map<U,Dispatch> grids;
    Fixture(Device& device,const Pipeline& a,const Pipeline& b,const IndirectValidator& check,U count):
        vk(device),generate(a),consume(b),validator(check),capacity(count),
        pad(std::max<VkDeviceSize>(16,vk.props.limits.minStorageBufferOffsetAlignment)),
        bytes(VkDeviceSize(capacity)*4),
        request(vk.buffer(2*pad+bytes+8,storage,true)),
        command(vk.buffer(2*pad+16,arguments)),
        result(vk.buffer(3*pad+bytes,output)),
        host(vk.buffer(2*pad+bytes,dst,true,true)),safe(vk.buffer(16,arguments)),
        data(capacity+2),params{capacity,width,0x3a44e17du,1013904223u},
        timer(vk),graph({vk.dev,vk.queue,vk.family}){
        auto v=attach();
        for(U i=0;i<capacity;++i)data[i+2]=i*257u+3;
        const Words counts{capacity,width,0,0};
        writer.emplace(generate,graph,v.generate,counts,Groups{1,1,1});
        indirect.emplace(consume,graph,v.descriptors(),params,validator,v.consume[2],v.consume[3],ceiling());
    }
    Groups ceiling()const{return consume.groupsForElements(capacity);}
    Views attach(){
        graph.reset();
        // Both the import and the descriptor start at nonzero offsets.
        auto in=graph.buffer("Input",{request.handle,pad,request.bytes-pad,storage},Owner::Upload);
        auto args=graph.buffer("Arguments",{command.handle,pad,command.bytes-pad,arguments});
        auto out=graph.buffer("Result",{result.handle,pad,result.bytes-pad,output});
        auto copy=graph.buffer("Copy",{host.handle,0,host.bytes,dst},Owner::Readback);
        auto checked=graph.buffer("Checked arguments",{safe.handle,0,16,arguments});
        Binding payload{in,Use::StorageRead,pad,bytes+8};
        return {{payload,Binding{args,Use::StorageWrite,pad,16}},
                {payload,Binding{out,Use::StorageWrite,pad,bytes},Binding{args,Use::Indirect,pad+4,12},
                 Binding{checked,Use::StorageWrite,0,16}},copy};
    }
    void clear(const Views& v){
        graph.task("Reset output and guards",Kind::Copy,{{v.consume[1].resource,Use::CopyDst}},
            [this](VkCommandBuffer cmd){vkCmdFillBuffer(cmd,result.handle,pad,host.bytes,guard);});
    }
    void exportResult(const Views& v){
        graph.task("Inspect output",Kind::Copy,{{v.consume[1].resource,Use::CopySrc},{v.host,Use::CopyDst}},
            [this](VkCommandBuffer cmd){
                VkBufferCopy copy{pad,0,host.bytes};
                vkCmdCopyBuffer(cmd,result.handle,host.handle,1,&copy);
            });
        graph.task("Read result",Kind::Copy,{{v.host,Use::HostRead}},[](VkCommandBuffer){});
    }
    void invalid(){
        auto v=attach();
        reject([&]{writer->add(graph,"Old epoch");},"stale");
        reject([&]{indirect->add(graph,"Missing args",v.descriptors());},"incomplete");
        auto changed=v.consume;
        changed[1].bytes-=4;
        reject([&]{indirect->add(graph,"Shifted",changed);},"physical range");
        changed=v.consume;
        changed[2].use=Use::StorageRead;
        reject([&]{indirect->add(graph,"Changed access",changed);},"changed access");
        const auto arg=v.consume[2],checked=v.consume[3];
        reject([&]{Dispatch d(consume,graph,v.descriptors(),{},validator,arg,checked,ceiling());},"push constant size");
        reject([&]{Dispatch d(consume,graph,v.consume,params,validator,arg,checked,ceiling());},"buffer count");
        auto badArgs=[&](Binding b){Dispatch d(consume,graph,v.descriptors(),params,validator,b,checked,ceiling());};
        reject([&]{badArgs({arg.resource,Use::Indirect,arg.offset,8});},"one aligned");
        reject([&]{badArgs({arg.resource,Use::Indirect,arg.offset-1,12});},"misaligned");
        reject([&]{badArgs({arg.resource,Use::StorageRead,arg.offset,12});},"indirect binding");
        reject([&]{badArgs({v.host,Use::Indirect,pad,12});},"usage");
        reject([&]{badArgs({checked.resource,Use::Indirect,0,12});},"dedicated");
        auto smallOutput=checked;
        smallOutput.bytes=12;
        reject([&]{Dispatch d(consume,graph,v.descriptors(),params,validator,arg,smallOutput,ceiling());},"dedicated");
        auto badUsage=checked;
        badUsage.resource=v.generate[1].resource;
        reject([&]{Dispatch d(consume,graph,v.descriptors(),params,validator,arg,badUsage,ceiling());},"dedicated");
        auto limited=vk.props.limits;
        limited.maxStorageBufferRange=8;
        Pipeline small(vk.dev,limited,consumer);
        reject([&]{Dispatch d(small,graph,v.descriptors(),params,Groups{1,1,1});},"storage buffer range");
        auto fields=v.generate;
        fields[0].use=Use::StorageUpdate;
        reject([&]{Dispatch d(generate,graph,fields,params,Groups{1,1,1});},"access mismatch");
        if(vk.props.limits.minStorageBufferOffsetAlignment>1){
            fields=v.generate;
            --fields[0].offset;
            reject([&]{Dispatch d(generate,graph,fields,params,Groups{1,1,1});},"misaligned");
        }
        for(size_t i=0;i<3;++i){
            Groups grid{1,1,1};
            grid[i]=vk.props.limits.maxComputeWorkGroupCount[i];
            Dispatch accepted(consume,graph,v.descriptors(),params,grid);
            if(grid[i]<UINT32_MAX){
                ++grid[i];
                reject([&]{Dispatch d(consume,graph,v.descriptors(),params,grid);},"group count");
            }
        }
        // Even a zero-sized operation must not initialize anything.
        Dispatch empty(consume,graph,v.descriptors(),params,Groups{1,0,1});
        empty.add(graph,"Empty");
        ensure(graph.tasks().empty(),"zero work published a write");
        writer->add(graph,"Make arguments",v.generate);
        indirect->add(graph,"Consume without initialization",v.consume);
        ensure(graph.bindings(graph.tasks().back())[1].use==Use::StorageUpdate,
               "indirect write ignored prior initialization");
        exportResult(v);
        reject([&]{graph.compile();},"initialization");
        v=attach();
        clear(v);
        indirect->add(graph,"Missing producer",v.consume);
        exportResult(v);
        reject([&]{graph.compile();},"initialization");
    }
    void withoutPush(){
        Pipeline p(vk.dev,vk.props.limits,Module{gridCode,"grid",{2,2,1},access,0});
        reject([&]{p.groupsForElements(7);},"one-dimensional");
        auto v=attach();
        request.write(data.data(),data.size()*4,2*pad);
        auto fields=std::array{v.consume[0],v.consume[1]};
        fields[1].bytes=32*4;
        Dispatch node(p,graph,fields,{},Groups{2,2,2});
        clear(v);
        node.add(graph,"Two by two by two");
        exportResult(v);
        graph.compile();
        vk.immediate([&](VkCommandBuffer cmd){graph.record(cmd);});
        graph.submitted(graph.generation());
        host.invalidate();
        auto* words=static_cast<const U*>(host.mapped);
        for(U i=0;i<host.bytes/4;++i){
            const U j=i-U(pad/4);
            const U expected=j<32?data[j+2]+j:guard;
            ensure(words[i]==expected,"no-push grid shape mismatch");
        }
    }
    void overwrite(){
        // Two writes to the same argument range and two independent
        // consumers. The second dispatch may replace only the first group.
        data[0]=1;data[1]=130;
        request.write(data.data(),data.size()*4,2*pad);
        auto v=attach();
        const Words counts{capacity,width,1,0};
        auto alternate=params;
        alternate[3]^=0xfedcba98u;
        Dispatch first(generate,graph,v.generate,counts,Groups{1,1,1});
        Dispatch second(consume,graph,v.descriptors(),alternate,validator,v.consume[2],v.consume[3],ceiling());
        clear(v);
        first.add(graph,"Produce three groups");
        indirect->add(graph,"Consume three groups",v.consume);
        writer->add(graph,"Overwrite with one group",v.generate);
        second.add(graph,"Consume one group");
        exportResult(v);
        graph.compile();
        vk.immediate([&](VkCommandBuffer cmd){graph.record(cmd);});
        graph.submitted(graph.generation());
        host.invalidate();
        auto* words=static_cast<const U*>(host.mapped);
        for(U i=0;i<host.bytes/4;++i){
            const U j=i-U(pad/4);
            const U add=j<64?alternate[3]:params[3];
            const U expected=j<130?((data[j+2]^params[2])*1664525u)+add:guard;
            ensure(words[i]==expected,"overwritten arguments did not affect only the second dispatch");
        }
    }
    Sample run(U raw,U bound,bool useIndirect){
        const U accepted=raw>capacity?0:raw;
        data[0]=raw;
        data[1]=bound;
        request.write(data.data(),data.size()*4,2*pad);
        auto v=attach();
        auto groups=consume.groupsForElements(accepted);
        const auto& direct=grids.try_emplace(groups[0],consume,graph,v.descriptors(),params,groups).first->second;
        auto begin=Clock::now();
        clear(v);
        timer.stamp(graph,false);
        writer->add(graph,"Produce",v.generate);
        if(useIndirect)indirect->add(graph,"Consume",v.consume);
        else direct.add(graph,"Consume",v.descriptors());
        timer.stamp(graph,true);
        exportResult(v);
        graph.compile();
        Sample sample;
        sample.graphUs=elapsed(begin);
        begin=Clock::now();
        vk.immediate([&](VkCommandBuffer cmd){
            auto started=Clock::now();
            graph.record(cmd);
            sample.recordUs=elapsed(started);
        });
        graph.submitted(graph.generation());
        sample.submitAndWaitUs=elapsed(begin)-sample.recordUs;
        sample.barriers=graph.stats().bufferBarriers;
        sample.gpuUs=timer.readUs();
        host.invalidate();
        auto* words=static_cast<const U*>(host.mapped);
        const U writes=std::min({capacity,bound,((accepted+63)/64)*64});
        const U prefix=U(pad/4);
        for(U i=0;i<host.bytes/4;++i){
            const U j=i-prefix;
            const U expected=j<writes?((data[j+2]^params[2])*1664525u)+params[3]:guard;
            if(words[i]!=expected)
                throw std::runtime_error("word mismatch at "+std::to_string(i)+" for count "+std::to_string(raw));
        }
        return sample;
    }
};

// Exercise a retired frame slot with two optional streams. For an absent
// stream the shader branches away, but all four descriptors remain valid.
void frameDispatch(Device& vk){
    static_assert(!std::is_copy_constructible_v<FrameDispatch>&&!std::is_copy_assignable_v<FrameDispatch>);
    constexpr U code[]{
#include "test_compute_streams.inc"
    };
    constexpr std::array kinds{Use::StorageRead,Use::StorageWrite,Use::StorageRead,Use::StorageWrite};
    constexpr Words both{1,0,3,2},single{1,0,1,0};
    constexpr U maxRows=65,bytes=maxRows*sizeof(U);
    std::array<Buffer,2> inputs{vk.buffer(bytes,storage,true),vk.buffer(bytes,storage,true)};
    std::array<Buffer,2> targets{vk.buffer(bytes,output),vk.buffer(bytes,output)};
    FrameDispatch slot(Pipeline(vk.dev,vk.props.limits,Module{code,"streams",{64,1,1},kinds,sizeof(Words)}));
    using Ports=std::array<Binding,4>;
    struct Shape {U rows[2];U generation,writes;};
    constexpr Shape shapes[]{
        {{65,0},1,4},{{65,0},1,0},{{65,7},1,2},{{65,7},2,1},{{65,7},2,0},
        {{65,1},2,2},{{0,1},2,2},{{0,65},2,4},{{1,65},2,2},{{1,65},2,0}
    };
    auto bind=[&](Graph& graph,Shape shape,U version){
        Ports ports{};
        U bound{};
        for(U k=0;k<2;++k){
            if(auto size=shape.rows[k]*sizeof(U)){
                const auto& b=inputs[k];
                auto source=k?gpu::bind(graph,"Host",b,Owner::Upload,0,size):
                    graph.external("External",{b.handle,0,size,b.usage,{},b.identity},
                        {test::queue(vk),{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},
                         version,42,shape.generation});
                auto target=gpu::bind(graph,"Result",targets[k],Owner::Slot,0,size);
                ports[bound++]={target,Use::StorageWrite};
                ports[bound++]={source,Use::StorageRead};
            }
        }
        return ports;
    };
    const U previousRejects=rejected;
    test::Frame earlier(vk),frame(vk);
    Resources pool(vk,1);
    auto& graph=frame.graph;
    uint64_t transferred=0;
    U updates=0;
    Id stale;
    for(U n=0;n<std::size(shapes);++n){
        const auto shape=shapes[n];
        const auto [a,b]=shape.rows;
        const auto count=a&&b?4u:2u;
        const auto& map=count==4?both:single;
        Words words{a,b,0x184bd0ffu^n,7u+13u*n};
        const auto values=words;
        auto seed=[&](U stream,U row){return 23u*row+77u*n+stream;};
        for(U k=0;k<2;++k)if(shape.rows[k]){
            std::array<U,maxRows> data{};
            for(U i=0;i<shape.rows[k];++i)data[i]=seed(k,i);
            inputs[k].write(data.data(),shape.rows[k]*sizeof(U));
        }
        graph.reset();
        pool.begin(graph,0);
        auto ports=bind(graph,shape,n+1);
        auto actual=std::span(ports).first(count);
        const Groups groups{(std::max(a,b)+width-1)/width,1,1};
        if(n==4){
            auto invalid=[&](const Ports& use,Words remap=Words{1,0,3,2}){
                slot.add(graph,"Invalid",use,remap,words,groups);
            };
            reject([&]{slot.add(graph,"",actual,map,words,groups);},"label");
            reject([&]{slot.add(graph,"Count",actual,std::span(map).first(3),words,groups);},"binding count");
            reject([&]{slot.add(graph,"Words",actual,map,{},groups);},"push constant");
            reject([&]{invalid(ports,{4,0,3,2});},"out of range");
            reject([&]{invalid(ports,{0,1,3,2});},"access mismatch");
            reject([&]{invalid(ports,single);},"unused");
            auto bad=ports;bad[1].resource=stale;
            reject([&]{invalid(bad);},"stale");
            bad=ports;bad[0].resource=ports[1].resource;
            reject([&]{invalid(bad);},"read-only");
            bad[0].resource=ports[3].resource;
            reject([&]{invalid(bad);},"read-only");
            bad=ports;bad[2]=ports[0];
            reject([&]{invalid(bad);},"overlapping");
            bad=ports;bad[3].resource=ports[0].resource;
            reject([&]{invalid(bad);},"overlapping");
            bad=ports;bad[3]=ports[1];bad[3].bytes=bytes;
            reject([&]{invalid(bad);},"duplicate");
            bad=ports;bad[3].bytes=bytes;
            reject([&]{invalid(bad);},"byte range");
            for(U i=0;i<3;++i){
                auto limit=vk.props.limits.maxComputeWorkGroupCount[i];
                auto grid=groups;grid[i]=0;
                reject([&]{slot.add(graph,"Empty",actual,map,words,grid);},"group count");
                if(limit!=UINT32_MAX){
                    grid[i]=limit+1;
                    reject([&]{slot.add(graph,"Too many",actual,map,words,grid);},"group count");
                }
            }
            ensure(graph.tasks().empty(),"Rejected frame input published a task");
        }
        auto writes=slot.add(graph,"Streams",actual,map,words,groups);
        updates+=writes;
        ensure(writes==shape.writes&&graph.tasks().size()==1&&graph.resources().size()==count&&
               graph.bindings(graph.tasks().front()).size()==count,"Incorrect frame binding cache or graph shape");
        stale=ports[1].resource;
        words[2]^=1;words[3]^=1;
        reject([&]{slot.add(graph,"Again",actual,map,words,groups);},"queued frame");
        if(n==4){
            // Rejection at graph admission, after resolving changed views,
            // must leave the queued task and its constants intact.
            Graph sealed(test::queue(vk));
            auto other=bind(sealed,shapes[5],49);
            sealed.cut("Seal",[](VkCommandBuffer){});
            sealed.compile();
            reject([&]{slot.add(sealed,"Replacement",other,both,words,groups);},"compiled");
        }
        std::array<ReadTicket,2> tickets{};
        U index=0;
        for(U k=0;k<2;++k)if(shape.rows[k]){
            tickets[k]=pool.readback(ports[index].resource);
            transferred+=shape.rows[k]*sizeof(U);
            index+=2;
        }
        frame.submit(pool);
        frame.finish(pool,0);
        ensure(graph.dependencies().empty(),"Frame introduced a wait");
        for(U k=0;k<2;++k)if(shape.rows[k]){
            auto data=pool.read(tickets[k]);
            ensure(data.size()==shape.rows[k]*sizeof(U),"Wrong frame readback length");
            for(U i=0;i<shape.rows[k];++i){
                U value{};std::memcpy(&value,data.data()+i*sizeof(U),sizeof(U));
                ensure(value==(k?seed(k,i)+values[3]:seed(k,i)^values[2]),"Wrong frame dispatch result");
            }
        }
    }
    const auto& stats=pool.stats();
    ensure(frame.submissions==std::size(shapes)&&!stats.copiedBytes&&!stats.uploadBytes&&
           stats.readbackBytes==transferred,"Unexpected frame transfer or submission");

    // Recycle an unsubmitted slot in a graph constructed earlier. Its
    // predecessor must neither record the new view nor re-arm its callback.
    graph.reset();
    auto a=bind(graph,shapes[2],51);
    auto b=bind(earlier.graph,shapes[2],52);
    const Words words{65,7,12,34};
    const Groups groups{2,1,1};
    slot.add(graph,"Abandoned",a,both,words,groups);
    slot.add(earlier.graph,"Replacement",b,both,words,groups);
    reject([&]{slot.add(graph,"Revived",a,both,words,groups);},"queued frame");
    reject([&]{frame.record();},"stale frame dispatch");
    ensure(!graph.recorded()&&!graph.completion(),"Stale frame became submittable");
    earlier.record();
    std::cout<<"frame_streams="<<frame.submissions<<" descriptor_writes="<<updates
             <<" frame_rejected="<<rejected-previousRejects<<" verification_bytes="<<transferred<<'\n';
}

void modules(Device& vk){
    auto bad=[&](Module m){Pipeline p(vk.dev,vk.props.limits,m);};
    auto m=consumer;
    m.spirv={};
    reject([&]{bad(m);},"SPIR-V");
    m=consumer;m.entry={};
    reject([&]{bad(m);},"entry");
    m=consumer;m.pushBytes=2;
    reject([&]{bad(m);},"push constant");
    m=consumer;m.pushBytes=vk.props.limits.maxPushConstantsSize+4;
    reject([&]{bad(m);},"push constant");
    m=consumer;m.workgroup[0]=0;
    reject([&]{bad(m);},"workgroup");
    m=consumer;m.workgroup[1]=vk.props.limits.maxComputeWorkGroupSize[1]+1;
    reject([&]{bad(m);},"workgroup");
    m=consumer;m.bindings={};
    reject([&]{bad(m);},"buffer count");
    auto limits=vk.props.limits;
    limits.maxComputeWorkGroupInvocations=width-1;
    reject([&]{Pipeline p(vk.dev,limits,consumer);},"workgroup");
    limits=vk.props.limits;
    limits.maxPerStageDescriptorStorageBuffers=1;
    reject([&]{Pipeline p(vk.dev,limits,consumer);},"buffer count");
    std::array invalid{Use::Uniform};
    m=consumer;m.bindings=invalid;
    reject([&]{bad(m);},"storage buffer");
    invalid[0]=Use::Sample;
    reject([&]{bad(m);},"sampled image count");
}
void report(const char* mode,const std::vector<Sample>& samples){
    auto median=[&](auto member){
        std::vector<double> values;
        for(auto& s:samples)values.push_back(s.*member);
        std::ranges::sort(values);
        return values[values.size()/2];
    };
    std::cout<<mode<<" samples="<<samples.size()
        <<" graph_us="<<median(&Sample::graphUs)<<" record_us="<<median(&Sample::recordUs)
        <<" fixture_submit_wait_us="<<median(&Sample::submitAndWaitUs)
        <<" gpu_compute_us="<<median(&Sample::gpuUs)<<" barriers="<<median(&Sample::barriers)<<'\n';
}
void exercise(Device& vk){
    modules(vk);
    const auto& limits=vk.props.limits;
    Pipeline generate(vk.dev,limits,producer);
    Pipeline consume(vk.dev,limits,consumer);
    const auto logicalLimit=std::uint64_t(limits.maxComputeWorkGroupCount[0])*width;
    ensure(consume.groupsForElements(logicalLimit)[0]==limits.maxComputeWorkGroupCount[0],"lost last group");
    reject([&]{consume.groupsForElements(logicalLimit+1);},"group count");
    reject([&]{consume.groupsForElements(UINT64_MAX);},"group count");
    IndirectValidator validator(vk.dev,limits);
    Fixture f(vk,generate,consume,validator,4099);
    f.invalid();
    f.withoutPush();
    f.overwrite();
    for(U n:{0u,1u,63u,64u,65u,129u,4099u,4100u,UINT32_MAX})
        for(U bound:{n,f.capacity})for(bool indirect:{false,true})f.run(n,bound,indirect);
    ensure(f.graph.stats().cacheHits>=30,"graph did not reuse stable dispatch plans");
    std::vector<Sample> direct,indirect;
    for(U i=0;i<65;++i){
        U n=i*53%f.capacity+1;
        for(U pass=0;pass<2;++pass){
            const bool gpu=(i+pass)%2!=0;
            (gpu?indirect:direct).push_back(f.run(n,n,gpu));
        }
    }
    report("direct",direct);report("indirect",indirect);
    U groups=std::min(65535u,limits.maxComputeWorkGroupCount[0]);
    Fixture scale(vk,generate,consume,validator,width*groups-1);
    for(bool gpu:{false,true})scale.run(scale.capacity,scale.capacity,gpu);
    std::cout<<"checked_pairs=84 gpu_max_groups_tested="<<groups
             <<" device_x_limit="<<limits.maxComputeWorkGroupCount[0]
             <<" overwrites=1 command_readbacks=0 command_offset="<<(2*f.pad+4)
             <<" cache_hits="<<f.graph.stats().cacheHits<<" rejected="<<rejected<<'\n';
}
} // namespace

int main(int argc,char** argv)try{
    const bool validation=argc==1;
    ensure(validation||(argc==2&&std::string_view(argv[1])=="--timing"),"expected --timing or no arguments");
    Device vk;
    vk.init({},validation,UINT32_MAX,14);
    exercise(vk);
    if(validation)frameDispatch(vk);
    vk.destroy();
    ensure(!vk.validationErrors&&!vk.validationWarnings,"Vulkan diagnostics during compute test");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
