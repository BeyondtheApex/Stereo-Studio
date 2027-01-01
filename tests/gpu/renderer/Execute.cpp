#include "renderer/Plan.hpp"
#include "gpu/Device.hpp"
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <filesystem>

void checkDiagnostics(studio::Device&,const std::filesystem::path&);

namespace {
using namespace studio;
using namespace studio::render;
using namespace std::filesystem;
template<class F> void reject(F f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Accepted an invalid renderer operation");
}
void validate(std::string_view test,std::span<const std::byte> data,uint32_t out){
    auto word=[&](size_t n){
        uint32_t v;
        std::memcpy(&v,data.data()+n*4,4);
        return v;
    };
    if(test=="Commands"){
        if(out==0)validate("Compute",data,0);
        else if(out==1){
            ensure(data.size()==152,"Fallback buffer length");
            for(unsigned i=0;i<38;++i)ensure(word(i)==i%19,"Empty or over-limit dispatch changed fallback");
        }else if(out%2==0)validate("Triangle",data,0);
        else{
            ensure(data.size()==96*64*4,"Guarded draw size");
            for(unsigned i=0;i<96*64;++i)ensure(word(i)==0xff000000,"Invalid draw was not rejected");
        }
    }else if(test=="Triangle"){
        ensure(data.size()==96*64*4,"Triangle buffer length");
        for(int y=0;y<64;++y)for(int x=0;x<96;++x){
            // Pixel centers cannot hit the sloped edges at this resolution.
            bool inside=y>=8&&y<56&&4*std::abs(2*x+1-96)<3*(112-2*y-1);
            ensure(word(y*96+x)==(inside?0xff0000ff:0xff000000),"Unexpected triangle coverage");
        }
    }else if(test=="Fullscreen"){
        ensure(data.size()==7*5*4,"Filter buffer length");
        for(unsigned i=0;i<35;++i)ensure(word(i)==UINT32_MAX-i*0x10003u,"Image fetch or color inversion mismatch");
    }else if(test=="Compute"){
        ensure(data.size()==19*4,"Compute length");
        for(unsigned i=0;i<19;++i)ensure(word(i)==i*3+7,"Compute result mismatch");
    }else if(test=="Stereo"){
        ensure(data.size()==32*16*2*4,"Stereo buffer length");
        for(int eye=0;eye<2;++eye)for(int y=0;y<16;++y)for(int x=0;x<32;++x){
            const auto near=x>=2+2*eye&&x<10+2*eye&&y>=2&&y<14;
            const auto far=x>=16+eye&&x<24+eye&&y>=2&&y<14;
            const auto stripe=x>=1&&x<31&&y>=6&&y<10;
            const auto id=near?1:stripe?3:far?2:0;
            const auto color=0xff000000u|(id?255u<<((id-1)*8):0);
            const auto z=std::bit_cast<uint32_t>(near?.25f:stripe?.375f:far?.5f:1.f);
            const auto expect=out==0?color:out==1?uint32_t(id?id+eye*10:0):z;
            auto v=word((eye*16+y)*32+x);
            if(v!=expect){
                std::fprintf(stderr,"field %u eye %d pixel %d %d got %x expected %x\n",out,eye,x,y,v,expect);
                throw std::runtime_error("Stereo coverage, object or depth mismatch");
            }
        }
    }else throw std::runtime_error("Unexpected test program");
}
void cacheReuse(Device& d,const path& folder){
    reject([&]{PipelineCache invalid(d,0);});
    PipelineCache cache(d);
    auto make=[&](std::string name,uint32_t builds,uint32_t hits){
        auto executor=std::make_unique<Executor>(cache,Plan::load(folder/(name+".ir.json")),2);
        auto c=executor->costs();
        ensure(c.pipelineBuilds==builds&&c.pipelineHits==hits&&c.submissions==0,"Pipeline cache key mismatch");
        return executor;
    };
    auto read=[&](Executor& e,Receipt r){
        STUDIO_VK(d.wait(r.point,10'000'000'000ull));
        ensure(e.ready(r),"Cached operation did not retire");
        return e.read(r,0).value();
    };
    auto original=make("Compute",1,0);
    auto a=original->execute(0).value();
    if(d.props.limits.maxComputeWorkGroupCount[1]<UINT32_MAX){
        const auto invalid=Plan::load(folder/"CacheOverflow.ir.json");
        reject([&]{Executor candidate(cache,invalid);});
    }
    auto edited=make("CacheCompute",0,1);
    auto b=edited->execute(0).value();
    // Dropping the cache generation with submissions in flight may not
    // invalidate either descriptor set or the executable objects.
    ensure(cache.size()==1,"Dynamic constants compiled a new pipeline");
    cache.clear();
    validate("Compute",read(*original,a),0);
    auto data=read(*edited,b);
    for(unsigned i=0;i<19;++i){
        uint32_t v;
        std::memcpy(&v,data.data()+4*i,4);
        ensure(v==5*i+13,"Shared pipeline leaked the old push constants");
    }
    make("Compute",1,0);
    make("Compute",0,1);
    make("Triangle",1,0);
    auto small=make("CacheViewport",0,1);
    auto image=read(*small,small->execute(0).value());
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<96;++x){
        const auto red=image[4*(y*96+x)];
        if(x>=48||y>=32)ensure(red==std::byte{0},"Cached pipeline used a previous viewport");
        if(x==24&&y==16)ensure(red==std::byte{255},"Cached viewport missing the triangle");
    }
    for(auto name:{"CacheFormat","CacheBlend","CacheCull","CacheLines"})make(name,1,0);
    make("Stereo",3,0);
    for(auto name:{"CacheDepth","CacheCompare","CacheMask"})make(name,1,2);
    make("Commands",1,7);
    auto streams=make("Stream",1,1);
    auto picture=read(*streams,streams->execute(0).value());
    ensure(picture.size()==8*4*4,"Interleaved image size");
    for(uint32_t i=0;i<32;++i){
        uint32_t pixel;
        std::memcpy(&pixel,picture.data()+i*4,4);
        ensure(pixel==0xff0000ff,"Interleaved input or sliced vertex offset");
    }
    make("CacheOffset",1,1);
    for(auto name:{"Sampling","CacheSampler","CacheBias","CacheSlope"}){
        const std::string_view variant=name;
        const unsigned builds=variant=="Sampling"?2:variant=="CacheSampler"?0:1;
        auto sample=make(name,builds,2-builds);
        auto receipt=sample->execute(0).value();
        auto pixels=read(*sample,receipt);
        auto depth=sample->read(receipt,1).value();
        ensure(pixels.size()==16*16&&depth.size()==16*4,"Sample test size");
        for(size_t i=0;i<16;++i){
            float v[4],z;
            std::memcpy(v,pixels.data()+16*i,16);
            std::memcpy(&z,depth.data()+4*i,4);
            const auto expected=variant=="CacheSampler"?1.f:.75f;
            if(v[0]!=1.f||std::abs(v[1]-expected)>=.005f||v[2]!=1.f||v[3]!=1.f){
                std::fprintf(stderr,"%s texel %zu got %f %f %f %f z=%f\n",name,i,v[0],v[1],v[2],v[3],z);
                throw std::runtime_error("Sampler state");
            }
            ensure(variant=="CacheBias"?z==.5f:z>.5f&&z<.51f,"Depth bias state");
        }
    }
    PipelineCache bounded(d,1);
    Executor first(bounded,Plan::load(folder/"Triangle.ir.json"));
    Executor second(bounded,Plan::load(folder/"Compute.ir.json"));
    Executor third(bounded,Plan::load(folder/"Triangle.ir.json"));
    ensure(bounded.size()==1&&first.costs().pipelineBuilds==1&&second.costs().pipelineBuilds==1&&
        third.costs().pipelineBuilds==1,"Capacity or independent cache domain");
    validate("Triangle",read(first,first.execute(0).value()),0);
    std::printf("Cache reuse, static variants, in-flight clear and bounded eviction passed\n");
}
void updates(Device& d,const path& folder){
    auto plan=Plan::load(folder/"Patch.ir.json");
    ensure(plan.workCount()==2,"Dropped an update dependency");
    Executor executor(d,plan,1);
    for(int i=0;i<3;i++){
        auto receipt=executor.execute(0).value();
        STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
        ensure(executor.ready(receipt),"Read/write submission did not retire");
        validate("Compute",executor.read(receipt,plan.output("numbers")).value(),0);
    }
    const auto c=executor.costs();
    ensure(c.copies==3&&c.dispatches==3&&c.resources.uploadBytes==76,"Update workload changed");
    std::puts("Read/write dependencies preserved between copies and compute");
}
void linked(Device& d,const path& folder){
    const auto a=Plan::load(folder/"Produce.ir.json"),b=Plan::load(folder/"Consume.ir.json");
    auto source=std::make_unique<Executor>(d,a,2);
    Executor consumer(d,b,2);
    const auto texture=b.input("screen"),transforms=b.input("transforms");
    auto inputs=[&](Receipt r){
        // Deliberately supply ports in a different order from the plan.
        return std::array{source->publish(r,a.output("screen"),texture),
                          source->publish(r,a.output("transforms"),transforms)};
    };
    auto verify=[&](Receipt r){
        STUDIO_VK(d.wait(r.point,10'000'000'000ull));
        ensure(consumer.ready(r),"Publication failed to retire");
        for(uint32_t i=0;i<3;++i)validate("Stereo",consumer.read(r,i).value(),i);
        auto image=consumer.read(r,3).value();
        ensure(image.size()==7*5*4,"Imported sample size");
        for(size_t i=0;i<image.size();++i)
            ensure(image[i]==std::byte(i%4?255:0),"Published red filtered to wrong color");
    };
    auto r=source->execute(0).value();
    reject([&]{source->read(r,0);});
    auto pair=inputs(r);
    constexpr VkBufferUsageFlags exported=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    ensure((pair[1].view.usage&exported)==exported,"Incomplete publication usage");
    reject([&]{consumer.execute(0);});
    auto bad=pair;
    bad[0].semantic=wire::RenderSemantic::Display;
    reject([&]{consumer.execute(0,bad);});
    bad=pair;bad[0].producer.ready.value=UINT64_MAX;
    reject([&]{consumer.execute(0,bad);});
    bad=pair;bad[1].view.bytes-=4;
    reject([&]{consumer.execute(0,bad);});
    bad=pair;bad[1].view.usage&=~VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    reject([&]{consumer.execute(0,bad);});
    bad=pair;bad[1].port=texture;
    reject([&]{consumer.execute(0,bad);});
    bad=pair;bad[0].sample.type=VK_IMAGE_VIEW_TYPE_CUBE;
    reject([&]{consumer.execute(0,bad);});
    bad={};
    auto first=consumer.execute(0,pair).value();
    auto second=consumer.execute(1,pair).value();
    pair={};
    STUDIO_VK(d.wait(second.point,10'000'000'000ull));
    ensure(source->ready(r)&&!source->execute(0),"Producer reused an allocation with two readers");
    verify(second);
    ensure(!source->execute(0),"Producer reused an allocation with one reader");
    verify(first);
    auto next=source->execute(0).value();
    reject([&]{inputs(r);});
    ensure(next.generation==r.generation+1,"Rejected submissions advanced generation");
    STUDIO_VK(d.wait(next.point,10'000'000'000ull));
    pair=inputs(next);
    for(auto& input:pair)input.select=Select::Completed;
    auto last=consumer.execute(0,pair).value();
    pair={};
    const auto costs=source->costs();
    ensure(!costs.resources.readbackBytes&&!costs.resources.uploadBytes&&!costs.resources.copiedBytes&&
           costs.submissions==2,"Host transfer on the device producer");
    source.reset(); // The reader still owns precisely the two published allocations.
    verify(last);
    const auto used=consumer.costs();
    ensure(used.resources.uploadBytes==120&&!used.resources.copiedBytes&&used.submissions==3&&
           used.guardDispatches==6&&used.draws==9&&used.dispatches==3,"Hidden bridge work");
    std::printf("Published inputs=2 versions=2 readers=2 producer_bytes=0 static=%llu read=%llu draws=%llu\n",
        used.resources.uploadBytes,used.resources.readbackBytes,used.draws);
}
void batches(Device& d,const path& folder){
    auto plan=Plan::load(folder/"Batches.ir.json");
    Executor executor(d,plan,1);
    auto buffer=[&](uint32_t bytes,VkBufferUsageFlags flags){
        return std::make_shared<Buffer>(d.buffer(bytes,flags|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,true));
    };
    auto args=buffer(80,VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    auto ix=buffer(24,VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    // The first command is invalid. Only the second one can draw.
    std::array<uint32_t,20> words{4,1,0,0,0,3,1,0,0,0};
    std::array<uint32_t,6> indices{0,1,2,0,1,3};
    args->write(words.data(),sizeof(words));
    ix->write(indices.data(),sizeof(indices));
    auto input=[&](const char* label,const auto& b){
        gpu::BufferView view{b->handle,0,b->bytes/2,b->usage,{},b->identity};
        return Input{plan.input(label),view,{d.graphQueue(),
            {VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},1,b->identity,1},b};
    };
    std::array pair{input("commands",args),input("indices",ix)};
    uint64_t frames=0;
    auto check=[&](bool covered,uint64_t builds){
        auto receipt=executor.execute(0,pair).value();
        STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
        ensure(executor.ready(receipt),"Batch did not retire");
        const auto pixels=executor.read(receipt,0).value();
        validate(covered?"Triangle":"Commands",pixels,3);
        auto c=executor.costs();
        ++frames;
        ensure(c.guardBuilds==builds&&c.guardDispatches==2*frames,"Stale guard or missing bounds check");
    };
    check(true,1);
    indices[2]=4;
    ix->write(indices.data(),sizeof(indices));
    ++pair[1].producer.version;
    check(false,1);
    indices[2]=2;
    ix->write(indices.data(),sizeof(indices));
    ++pair[1].producer.version;
    check(true,1);
    pair[1].view.offset=12;
    check(false,2);
    pair[1].view.offset=0;
    check(true,3);
    pair[0].view.offset=40;
    check(false,4);
    pair[0].view.offset=0;
    check(true,5);
    ++pair[1].producer.generation;
    check(true,6);
    pair[1].lease=std::make_shared<std::shared_ptr<Buffer>>(ix);
    check(true,7);
    auto other=buffer(24,VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    other->write(indices.data(),sizeof(indices));
    pair[1]=input("indices",other);
    check(true,8);
    std::puts("Indexed batches, contents, offsets, generation and owner changes passed");
}
void arithmetic(Device& base,const path& folder){
    auto live=Plan::load(folder/"Arithmetic.ir.json");
    auto dead=Plan::load(folder/"DeadArithmetic.ir.json");
    const auto needs=live.arithmeticFeatures();
    ensure(live.workCount()==1&&needs.float16&&needs.int16,"Missing 16-bit capability");
    ensure(!base.arithmetic.float16&&!base.arithmetic.int16&&
        base.arithmetic.permits(dead.arithmeticFeatures()),"Dead shader requested arithmetic");
    reject([&]{Executor missing(base,live,1);});
    DeviceBootstrap boot;
    boot.arithmetic=needs;
    Device requested;
    requested.init(boot,true,UINT32_MAX,14);
    if(requested.arithmetic.permits(needs)){
        Executor executor(requested,live,1);
        auto receipt=executor.execute(0).value();
        STUDIO_VK(requested.wait(receipt.point,10'000'000'000ull));
        auto pixels=executor.read(receipt,0).value();
        std::array<uint32_t,4> expected{3,6,9,12};
        ensure(pixels.size()==sizeof(expected)&&!std::memcmp(pixels.data(),expected.data(),sizeof(expected)),
            "Incorrect half/integer arithmetic");
        std::puts("Opt-in shaderFloat16 and shaderInt16 execution passed");
    }else reject([&]{Executor missing(requested,live,1);});
    requested.destroy();
    ensure(!requested.validationWarnings&&!requested.validationErrors,"Arithmetic validation diagnostics");
}
void run(Device& d,const path& folder,const std::string& name){
    auto plan=Plan::load(folder/(name+".ir.json"));
    const bool stereo=name=="Stereo";
    const bool commands=name=="Commands";
    ensure(plan.workCount()==(commands?13:stereo?3:1),"Wrong reachable operation count");
    ensure(plan.output(name=="Compute"||commands?"numbers":"image")==0,"Output order");
    reject([&]{plan.output("absent");});
    Executor executor(d,plan,2);
    reject([&]{executor.execute(2);});
    std::array<Receipt,2> previous{};
    for(uint32_t round=0;round<4;++round){
        std::array<Receipt,2> submitted{};
        for(uint32_t i=0;i<2;++i){
            auto next=executor.execute(i);
            ensure(next.has_value(),"Retired slot unavailable");
            submitted[i]=*next;
            if(round)reject([&]{executor.read(previous[i],0);});
        }
        for(auto r:submitted){
            STUDIO_VK(d.wait(r.point,10'000'000'000ull));
            ensure(executor.ready(r),"Queue receipt did not retire");
            for(uint32_t out=0;out<plan.description().outputs.size();++out){
                auto bytes=executor.read(r,out);
                ensure(bytes.has_value(),"Missing output");
                validate(name,*bytes,out);
            }
        }
        previous=submitted;
    }
    auto stats=executor.costs();
    const bool compute=name=="Compute";
    ensure(stats.pipelineBuilds==(commands?3:stereo?3:1)&&stats.pipelineHits==(commands?5:0)&&stats.submissions==8&&stats.copies==(commands?40:0)&&
           stats.draws==(commands?32:compute?0:stereo?16:8)&&stats.dispatches==(commands?32:compute||stereo?8:0),
           "Repeated compilation or hidden work");
    ensure(stats.guardBuilds==(commands?14:0)&&stats.guardDispatches==(commands?72:0),"Guard lifetime or command count");
    const auto uploaded=commands?100u:compute?76u:name=="Fullscreen"?140u:stereo?28u:0u;
    ensure(stats.resources.uploadBytes==uploaded,"Static upload repeated");
    // Every submission resolves its attachment. The two private sampled
    // images, one per slot, need their descriptors resolved only once.
    if(name=="Fullscreen")ensure(stats.resources.viewHits==stats.submissions+2,
        "Repeated immutable image view lookup or skipped a color attachment");
    ensure(stats.descriptorWrites==(commands?14:compute||stereo?4:name=="Fullscreen"?2:0),"Unchanged descriptors rewritten");
    std::printf("%s slots=2 submissions=%llu draws=%llu dispatches=%llu uploaded=%llu read=%llu descriptors=%llu\n",
        name.c_str(),stats.submissions,stats.draws,stats.dispatches,stats.resources.uploadBytes,
        stats.resources.readbackBytes,stats.descriptorWrites);
}
}
int main(int argc,char** argv)try{
    if(argc==3&&std::string_view(argv[1])=="--check"){
        auto plan=Plan::load(argv[2]);
        std::printf("Admitted %u steps\n",plan.workCount());
        return 0;
    }
    ensure(argc>=2,"Expected a program directory");
    Device device;
    device.init({},true,UINT32_MAX,14);
    if(argc==3&&std::string_view(argv[2])=="Linked")linked(device,argv[1]);
    else if(argc==3&&std::string_view(argv[2])=="Diagnostics")checkDiagnostics(device,argv[1]);
    else if(argc==3)run(device,argv[1],argv[2]);
    else for(auto name:{"Triangle","Fullscreen","Compute","Stereo","Commands"})run(device,argv[1],name);
    if(argc==2){
        linked(device,argv[1]);cacheReuse(device,argv[1]);updates(device,argv[1]);
        batches(device,argv[1]);arithmetic(device,argv[1]);
    }
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Renderer validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Renderer: %s\n",e.what());return 1;
}
