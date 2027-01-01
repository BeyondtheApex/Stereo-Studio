#include "../standard/TableSamples.hpp"
#include "gpu/graph/Commands.hpp"
#include "renderer/TextureStream.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <string>

namespace {
using namespace studio;
using namespace studio::render;
using namespace studio::tables;
using namespace studio::gpu;
using std::filesystem::path;

void indices(Device& d,const Plan& plan){
    TextureSlots slots(plan,"probe",5),foreign(plan,"probe",5);
    ensure(slots.size()==2,"Uninitialized tail exposed as active indices");
    reject([&]{TextureSlots wrong(plan,"probe",1);},"external table");
    reject([&]{TextureSlots absent(plan,"missing",5);},"active texture");
    Commands commands(d,d.graphQueue(),2);
    TextureStream stream(d,plan,"page.a",2);
    auto publish=[&](uint32_t i,uint32_t pixel){
        ensure(commands.begin(i)&&stream.record(commands.graph(),i+1,std::as_bytes(std::span(&pixel,1))),
            "No free image version");
        return stream.publish(commands.commit("Index version"));
    };
    auto a=publish(0,11),b=publish(1,22);
    reject([&]{slots.publish(2,a);},"out of range");
    auto bad=a;
    bad.sample.extent.width=2;
    reject([&]{slots.publish(0,bad);},"Invalid texture index");
    auto first=slots.publish(0,a).value(),second=slots.publish(1,a).value();
    reject([&]{slots.publish(0,b);},"Occupied");
    reject([&]{foreign.get(first);},"Stale");
    Executor reader(d,plan,2);
    auto submit=[&](uint32_t slot,TextureIndex x,TextureIndex y){
        const std::array<Input,2> inputs{slots.get(x),slots.get(y)};
        return reader.execute(slot,inputs).value();
    };
    auto check=[&](Receipt r,uint32_t x,uint32_t y){
        STUDIO_VK(d.wait(r.point,10'000'000'000ull));
        auto values=reader.read(r,0).value();
        std::array expected{x,y,0xffffu};
        ensure(values.size()==sizeof(expected)&&!std::memcmp(values.data(),expected.data(),values.size()),
               "Wrong texture index result or invalid index fallback");
    };
    {
        // Fail after the first pin was attached. Cancel must drop that
        // pin, leave the queue untouched and accept the same slot again.
        auto x=foreign.publish(0,a).value(),y=foreign.publish(1,a).value();
        const auto before=d.latest();
        {
            std::array<Input,2> inputs{foreign.get(x),foreign.get(y)};
            inputs[1].producer.version++;
            reject([&]{reader.execute(0,inputs);},"Conflicting image publication");
        }
        foreign.release(x);foreign.release(y);
        ensure(d.latest()==before&&foreign.publish(0,b)&&foreign.publish(1,a),"Failed recording retained a texture index");
    }
    // Two addresses share one image. Import coalescing must not drop
    // either logical lease. No caller-owned index snapshot survives here.
    const auto old=submit(0,first,second);
    slots.release(first);slots.release(second);
    reject([&]{slots.get(first);},"Stale");
    reject([&]{slots.release(first);},"Stale");
    ensure(!slots.publish(0,b)&&!slots.publish(1,b),"In-flight index reuse");
    check(old,11,11);
    auto next=slots.publish(0,b).value(),other=slots.publish(1,a).value();
    ensure(next.generation>first.generation&&other.generation>second.generation,"Index reuse lost generation");
    reject([&]{slots.get(second);},"Stale");
    auto retained=slots.get(next);
    auto current=submit(0,next,other);
    slots.release(next);
    check(current,22,11);
    ensure(!slots.publish(0,a),"Reclaimed live index snapshot");
    retained={};
    auto restored=slots.publish(0,a).value();
    check(submit(1,restored,other),11,11);
    const auto costs=reader.costs();
    ensure(costs.lateDescriptorWrites==5&&costs.descriptorsAllocated==12,"Unexpected index descriptor writes");
    // A shared owner can keep multiple native images alive. Holding that
    // owner is not evidence that the current descriptor still names image A.
    auto both=std::make_shared<std::array<Input,2>>(std::array{a,b});
    std::array<Input,2> inputs{slots.get(restored),slots.get(other)};
    for(auto& in:inputs){
        in.lease=both;
        in.sample.scope.reset();
        in.producer.ready=b.producer.ready;
    }
    check(reader.execute(0,inputs).value(),11,11);
    const auto written=reader.costs().lateDescriptorWrites;
    std::swap(inputs[0],inputs[1]);
    for(auto& in:inputs)++in.producer.version;
    check(reader.execute(0,inputs).value(),11,11);
    ensure(reader.costs().lateDescriptorWrites==written,"Unchanged external views rewritten");
    for(auto& in:inputs){
        in.sample=b.sample;
        in.sample.scope.reset();
    }
    check(reader.execute(0,inputs).value(),22,22);
    ensure(reader.costs().lateDescriptorWrites==written+2,"Changed views under one owner missed");
    auto wrong=inputs;
    for(auto& in:wrong)in.sample.type=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    reject([&]{reader.execute(0,wrong);},"Unpublished image range or view type");
    check(reader.execute(0,inputs).value(),22,22);
    ensure(reader.costs().lateDescriptorWrites==written+4,"Failed recording left stale descriptors");
    std::printf("indices=2 generations=5 snapshots=1 stale=3 lateWrites=%llu\n",costs.lateDescriptorWrites);
}

void limits(Device& d,const Plan& plan){
    auto& c=d.indexingLimits;
    const auto before=d.latest();
    auto reduce=[&](uint32_t& cap,uint32_t value,const char* diagnostic){
        auto old=cap;cap=value;
        reject([&]{Executor rejected(d,plan,1);},diagnostic);
        cap=old;
        ensure(!d.updateAfterBindDescriptors&&d.latest()==before,"Limit rejection leaked a reservation");
    };
    // Only 35 table elements are initialized. Device admission must still
    // charge the full 256-entry layout and the additional scalar textures.
    reduce(c.maxDescriptorSetUpdateAfterBindSampledImages,255,"descriptor set limit");
    reduce(c.maxPerStageDescriptorUpdateAfterBindSampledImages,255,"Per-stage descriptor limit");
    reduce(c.maxPerStageUpdateAfterBindResources,255,"Per-stage descriptor limit");
    reduce(c.maxUpdateAfterBindDescriptorsInAllPools,1,"pool limit");
    for(bool* feature:{&d.images.runtimeArrays,&d.images.variableDescriptors,&d.images.partiallyBound,
                       &d.images.updateAfterBind}){
        ensure(*feature,"Missing optional feature");
        *feature=false;
        reject([&]{Executor wrong(d,plan,1);},"image features");
        *feature=true;
    }
    ensure(!d.updateAfterBindDescriptors&&d.latest()==before,"Capability rejection leaked a reservation");
}

void reload(Device& d,const Plan& plan,const Plan& resized,const Plan& noLate,const Images& expected){
    PipelineCache cache(d);
    Executor original(cache,plan,2);
    const auto a=original.execute(0).value();
    auto& limit=d.indexingLimits.maxUpdateAfterBindDescriptorsInAllPools;
    const auto old=limit;
    limit=uint32_t(original.costs().descriptorsAllocated);
    reject([&]{Executor full(cache,resized,2);},"pool limit");
    ensure(d.updateAfterBindDescriptors==limit,"Failed generation leaked descriptors");
    limit=old;
    Executor changed(cache,resized,2);
    ensure(!changed.costs().pipelineBuilds&&changed.costs().pipelineHits==plan.workCount()&&
        changed.costs().descriptorsAllocated<original.costs().descriptorsAllocated,
        "Variable count affected the pipeline key");
    const auto b=changed.execute(1).value();
    Executor early(cache,noLate,2);
    ensure(early.costs().pipelineBuilds&&!early.costs().lateDescriptorWrites,"Reused incompatible binding flags");
    cache.clear();
    ensure(read(d,changed,b,resized)==expected&&read(d,original,a,plan)==expected,
        "In-flight replacement changed materials");
    auto start=original.costs();
    const auto lateSets=(start.descriptorsAllocated-changed.costs().descriptorsAllocated)/(2*4);
    ensure(lateSets&&start.lateDescriptorWrites==35*lateSets,"Late material table not updated after bind");
    ensure(read(d,original,original.execute(0).value(),plan)==expected&&
        original.costs().descriptorWrites==start.descriptorWrites,"Static late table rewritten");
    std::printf("resizedHits=%llu descriptors=%llu resized=%llu lateWrites=%llu\n",
        changed.costs().pipelineHits,start.descriptorsAllocated,changed.costs().descriptorsAllocated,
        start.lateDescriptorWrites);
}

Images validate(Device& d,const Plan& plan,const char* strategy){
    Executor reader(d,plan,2);
    auto a=reader.execute(0).value(),b=reader.execute(1).value();
    auto result=read(d,reader,a,plan);
    ensure(result.size()==11&&result==read(d,reader,b,plan),"Unexpected table attachments");
    const auto c=reader.costs();
    std::printf("verified=%s outputs=%zu draws=%llu writes=%llu late=%llu descriptors=%llu peak=%llu\n",
        strategy,result.size(),c.draws/2,c.descriptorWrites,c.lateDescriptorWrites,
        c.descriptorsAllocated,c.resources.peakBytes);
    return result;
}
bool supported(const Device& d,uint32_t page,bool late=false){
    const auto& l=d.props.limits;
    const auto& x=d.indexingLimits;
    // Lit guides use three additional sampled images, four storage
    // buffers and five color outputs at fragment stage.
    return d.sampledImageIndexing&&(late?
        x.maxPerStageDescriptorUpdateAfterBindSampledImages>=page+3&&
        x.maxDescriptorSetUpdateAfterBindSampledImages>=page+3&&x.maxPerStageUpdateAfterBindResources>=page+12:
        l.maxPerStageDescriptorSampledImages>=page+3&&l.maxDescriptorSetSampledImages>=page+3&&
        l.maxPerStageResources>=page+12);
}
void verify(const path& directory){
    auto load=[&](std::string name){return Plan::load(directory/(name+".ir.json"));};
    auto direct=load("direct"),small=load("small"),wide=load("wide"),runtime=load("runtime"),
        variable=load("variable"),partial=load("partial"),late=load("late");
    ensure(!direct.imageFeatures().runtimeArrays&&!wide.imageFeatures().updateAfterBind&&
        !direct.requiresSampledImageIndexing()&&runtime.imageFeatures().runtimeArrays&&
        !runtime.imageFeatures().variableDescriptors&&!runtime.imageFeatures().partiallyBound&&
        !runtime.imageFeatures().updateAfterBind&&variable.imageFeatures().variableDescriptors&&
        !variable.imageFeatures().partiallyBound&&partial.imageFeatures().partiallyBound&&
        !partial.imageFeatures().variableDescriptors,"Wrong live table requirements");
    Images reference;
    {
        Device d;
        DeviceBootstrap boot;
        boot.sampledImageIndexing=true;
        d.init(boot,true,UINT32_MAX,14);
        ensure(!d.images.runtimeArrays&&!d.images.updateAfterBind,"Optional features enabled by default");
        reject([&]{Executor invalid(d,late,1);},"image features");
        reference=validate(d,direct,"direct");
        if(supported(d,16))
            ensure(validate(d,small,"small")==reference,"Fixed fallback changed materials");
        d.destroy();
        ensure(!d.validationWarnings&&!d.validationErrors,"Fallback diagnostics");
    }
    Device d;
    DeviceBootstrap boot;
    boot.images=late.imageFeatures();
    d.init(boot,true,UINT32_MAX,14);
    auto compare=[&](const Plan& p,const char* label,uint32_t capacity){
        const auto needs=p.imageFeatures();
        if(!d.images.permits(needs)||!supported(d,capacity,needs.updateAfterBind))return false;
        ensure(validate(d,p,label)==reference,"Runtime and fixed attachments differ");
        return true;
    };
    compare(wide,"wide",256);
    compare(runtime,"runtime",35);
    compare(variable,"variable",256);
    compare(partial,"partial",256);
    if(compare(late,"late",256)){
        {
            Executor rejected(d,load("invalid-index"),1);
            auto receipt=rejected.execute(0).value();
            STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
            auto ids=rejected.read(receipt,0).value();
            ensure(ids.size()==2*80*48*4&&std::ranges::all_of(ids,[](auto v){return v==std::byte{};}),
                "Invalid material index was not discarded");
        }
        limits(d,late);
        if(supported(d,256))reload(d,late,load("resized"),load("early"),reference);
        ensure(!d.updateAfterBindDescriptors,"Leaked late descriptor pool");
        indices(d,load("Indices"));
    }else std::puts("Late binding unavailable. Scalar fallback verified.");
    d.destroy();
    ensure(!d.validationWarnings&&!d.validationErrors,"Bindless diagnostics");
}

void measure(Device& d,const Plan& plan){
    using Clock=std::chrono::steady_clock;
    auto elapsed=[](Clock::time_point a,Clock::time_point b){
        return std::chrono::duration_cast<std::chrono::nanoseconds>(b-a).count();
    };
    const auto start=Clock::now();
    Executor renderer(d,plan,3);
    renderer.enableTiming();
    const auto built=Clock::now();
    auto images=read(d,renderer,renderer.execute(0).value(),plan);
    for(unsigned slot=1;slot<3;slot++)
        ensure(read(d,renderer,renderer.execute(slot).value(),plan)==images,"Slot mismatch");
    const auto before=renderer.costs();
    constexpr uint32_t warm=24,frames=180;
    struct Row {int64_t cpu{},wait{};double gpu{};};
    std::array<Row,warm+frames> rows;
    for(unsigned frame=0;frame<rows.size();frame++){
        const auto a=Clock::now();
        auto receipt=renderer.execute(frame%3,{},{},HostCopies::Omit).value();
        const auto b=Clock::now();
        STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
        const auto c=Clock::now();
        auto gpu=renderer.gpuMilliseconds(receipt).value();
        rows[frame]={elapsed(a,b),elapsed(b,c),gpu};
    }
    const auto after=renderer.costs();
    ensure(after.descriptorWrites==before.descriptorWrites&&after.descriptorsAllocated==before.descriptorsAllocated&&
        after.resources.uploadBytes==before.resources.uploadBytes&&
        after.draws-before.draws==uint64_t(rows.size())*plan.workCount(),"Changed timed workload");
    ensure(read(d,renderer,renderer.execute(0).value(),plan)==images,"Timing changed readback");
    std::printf("build_ns=%lld draws=%u writes=%llu late=%llu allocated=%llu peak=%llu upload=%llu\n",
        static_cast<long long>(elapsed(start,built)),plan.workCount(),after.descriptorWrites,after.lateDescriptorWrites,
        after.descriptorsAllocated,after.resources.peakBytes,after.resources.uploadBytes);
    for(unsigned i=warm;i<rows.size();i++)
        std::printf("frame %u %lld %lld %.9f\n",i-warm,static_cast<long long>(rows[i].cpu),
            static_cast<long long>(rows[i].wait),rows[i].gpu);
}
} // namespace
int main(int argc,char** argv)try{
    if(argc==2)verify(argv[1]);
    else{
        ensure(argc==3&&std::string_view(argv[1])=="--measure","Expected plans directory or --measure plan");
        const auto plan=Plan::load(argv[2]);
        Device d;
        DeviceBootstrap boot;
        boot.images=plan.imageFeatures();
        boot.sampledImageIndexing=plan.requiresSampledImageIndexing();
        d.init(boot,false,UINT32_MAX,14);
        measure(d,plan);
        d.destroy();
    }
    return 0;
}catch(const std::exception& e){std::fprintf(stderr,"Bindless: %s\n",e.what());return 1;}
