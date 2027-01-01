// No count or staging read is allowed between consuming the published
// buffer, generating arguments, validating them and indirect dispatch.
// The sole fence also covers the test-only reference downloads.
#include "../TestFrame.hpp"
#include "../QueueGate.hpp"
#include "Timer.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "bridge/SamplePass.hpp"
#include "bridge/PhysicsDevice.hpp"
#include "bridge/FrozenPhysics.hpp"
#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fstream>
#include <string_view>
#include <iostream>

namespace {
using studio::bridge::FrozenPhysics;
using studio::bridge::PhysicsBinding;
using studio::bridge::PhysicsBindings;
using studio::bridge::PhysicsImports;
using studio::bridge::PhysicsPresentation;
using studio::bridge::PhysicsSource;
using studio::bridge::SamplePass;
using studio::bridge::physicsDevice;
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using Channel=PhysicsSample::Buffer;
using Words=std::array<uint32_t,4>;
using Commit=PhysicsCommitStatus;
constexpr uint32_t argCode[]{
#include "test_compute_physicalArgs.inc"
};
constexpr uint32_t readCode[]{
#include "test_compute_physicalRead.inc"
};
constexpr std::array access{Use::StorageRead,Use::StorageWrite};
constexpr uint32_t width=64,capacity=4096,sentinel=0xdeadbabeu;
constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
constexpr auto indirectUsage=storage|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

struct Kernels {
    Pipeline prepare,read;
    IndirectValidator validator;
    SamplePass interpolate;
    explicit Kernels(Device& d):
        prepare(d.dev,d.props.limits,{argCode,"physicalArgs",{1,1,1},access,sizeof(Words)}),
        read(d.dev,d.props.limits,{readCode,"physicalRead",{width,1,1},access,sizeof(Words)}),
        validator(d.dev,d.props.limits),interpolate(d,1,TemporalAsset::preset()){}
};

uint32_t word(std::span<const std::byte> bytes,size_t offset) {
    ensure(offset+4<=bytes.size(),"Read outside test reference");
    uint32_t value;
    std::memcpy(&value,bytes.data()+offset,sizeof(value));
    return value;
}

enum class Inspect { None,Positions,Audit };
struct SpherePass {
    Resources::Index args,checked,destination;
    ReadTicket input,request,command,spheres;
    size_t operations{};
    explicit SpherePass(Resources& pool)
        :args(pool.buffer(16,indirectUsage)),checked(pool.buffer(16,indirectUsage)),
         destination(pool.buffer((capacity+1)*sizeof(Words),storage|VK_BUFFER_USAGE_TRANSFER_DST_BIT)){}
    void add(Kernels& k,Resources& pool,Graph& g,const PhysicsBinding& view,Channel channel,float radius,
             Inspect inspect=Inspect::Audit) {
        const auto source=Binding{view.id,Use::StorageRead};
        const auto argId=pool.bind(args),safe=pool.bind(checked),out=pool.bind(destination);
        pool.fill(out,sentinel);
        const std::array generate{source,Binding{argId,Use::StorageWrite}};
        const Words layout{uint32_t(view.firstByte),view.strideBytes,view.statusByte,width};
        Dispatch(k.prepare,g,generate,layout,Groups{1,1,1}).add(g,"Physical work count");

        const auto xyz=channel==Channel::Pose?STUDIO_POSE_XYZ:0u;
        const Words payload{uint32_t(view.firstByte),view.strideBytes,xyz,std::bit_cast<uint32_t>(radius)};
        const std::array consume{source,Binding{out,Use::StorageWrite}};
        Dispatch(k.read,g,consume,payload,k.validator,{argId,Use::Indirect,0,12},
                 {safe,Use::StorageWrite},k.read.groupsForElements(capacity)).add(g,"Physical spheres");
        operations=g.tasks().size();

        if(inspect==Inspect::None)return;
        if(inspect==Inspect::Positions){
            spheres=pool.readback(out,view.elementCount*sizeof(Words));
            return;
        }
        input=pool.readback(view.id);request=pool.readback(argId);
        command=pool.readback(safe);spheres=pool.readback(out);
    }
    void validate(Resources& pool,const PhysicsBinding& view,Channel channel,float radius)const{
        const auto xyz=channel==Channel::Pose?uint32_t(STUDIO_POSE_XYZ):0u;
        const auto raw=pool.read(input),argsData=pool.read(request),safeData=pool.read(command);
        const auto data=pool.read(spheres);
        const auto count=view.elementCount;
        ensure(count<=capacity,
               "Invalid effective row count");
        if(view.statusByte!=UINT32_MAX)ensure(!word(raw,view.statusByte),"Invalid pose status");
        const Words expected{(count+width-1)/width,1,1,count};
        ensure(!std::memcmp(argsData.data(),expected.data(),16) &&
               !std::memcmp(safeData.data(),expected.data(),12) && !word(safeData,12),
               "Indirect bounds disagree with source");
        for(uint32_t i=0;i<count;++i) {
            const size_t address=view.firstByte+size_t(i)*view.strideBytes+xyz;
            ensure(address+12<=raw.size() && !std::memcmp(data.data()+i*16,raw.data()+address,12) &&
                   word(data,i*16+12)==std::bit_cast<uint32_t>(radius),"Physical sphere differs from CPU reference");
        }
        for(size_t i=size_t(count)*16;i<data.size();i+=4)
            ensure(word(data,i)==sentinel,"Indirect write after last active row");
    }
};

void run(Device& d,Kernels& k,SimulationStream& world,const PhysicsConfig& cfg,Channel channel,bool blend) {
    auto current=world.latest();
    PhysicsRead previous;
    ensure(current && current->state.output==PhysicsOutput::DeviceOnly,"Device producer required");
    if(blend) {
        auto endpoints=world.presentation(current,.4375);
        ensure(endpoints.match==PhysicsMatch::Between,"Expected consecutive publications");
        previous=std::move(endpoints.a);
    }
    test::QueueGate gate(d);
    Resources pool(d,1);
    test::Frame frame(d);
    auto& g=frame.graph;
    SpherePass pass(pool);
    pool.begin(g,0);
    PhysicsImports high(g,current),low(g,previous);
    PhysicsPresentation results{};
    if(blend) {
        auto state=current->state;
        k.interpolate.prepare(0,previous,current,.4375f,state);
        results=k.interpolate.schedule(g,0,low,high);
    }
    const PhysicsBindings bindings{high,results,low,23};
    const auto view=bindings.get(PhysicsSource::Presented,channel).value();
    // All authored spheres in this test have one radius. The pad radius is
    // a test culling bound. Particle radius comes from the publication.
    const auto radius=channel==Channel::Fluid?current->state.dynamics.fluidRadius:
        channel==Channel::Pad?.01f:cfg.bodies.empty()?cfg.propRadius:cfg.bodies.front().radius;
    pass.add(k,pool,g,view,channel,radius);
    ensure(pass.operations==(blend?5:4) && !pool.stats().uploadBytes,"Per-body dispatch or host upload");
    uint64_t retainedBytes{};
    try {
        frame.submit(pool,gate.handle);
        ensure(!pool.retire(0) && vkGetFenceStatus(d.dev,frame.fence)==VK_NOT_READY,
               "Frame retired despite a blocked reader");
        test::rejects([&]{pool.read(pass.command);},"Observed an unretired command");
        const auto pinned=world.stats();
        retainedBytes=pinned.pinnedBytes;
        const auto expected=current->state.gpu.bytes+current->state.dynamics.pad.range+current->state.dynamics.fluid.range;
        ensure(retainedBytes==expected*(blend?2:1) && pinned.pinned==(blend?2:1) &&
               world.reset(cfg)==Commit::ReaderPressure,
               "Slow consumer allowed a publication to be reused");
    } catch(...){gate.signal();throw;}
    gate.signal();
    frame.finish(pool,0);
    current.reset();previous.reset();
    const auto released=world.stats();
    ensure(!released.pinned && !released.pinnedBytes,"Completed frame leaked a physical lease");
    pass.validate(pool,view,channel,radius);
    const auto count=view.elementCount;
    ensure(channel!=Channel::Pose||count==cfg.bodies.size(),"Count disagrees with scene");
    const auto metrics=world.solver().metrics();
    ensure(frame.submissions==1 && !metrics.bodyReadbacks && !metrics.errors &&
           !pool.stats().uploadBytes && !pool.stats().copiedBytes,"Unexpected copy or host dependency");
    std::cout<<"source="<<channel<<" blend="<<blend<<" rows="<<count<<" groups="<<((count+width-1)/width)
             <<" tasks="<<pass.operations<<" submissions="<<frame.submissions<<" input_bytes="<<view.bufferBytes
             <<" pinned_bytes="<<retainedBytes<<" upload_bytes="<<pool.stats().uploadBytes<<" verification_bytes="<<pool.stats().readbackBytes<<'\n';
}

// Consumer clocks may diverge from the simulation for many samples. Retain
// only the copied bytes across these clocks, never a solver slot or handle.
template<class F>void refuse(F fn,std::string_view message) {
    try{fn();}
    catch(const std::logic_error& e){
        if(std::string_view(e.what()).find(message)!=std::string_view::npos)return;
        throw;
    }
    throw std::runtime_error("Invalid freeze accepted");
}

void detached(Device& d,Kernels& k,SimulationStream& world,const PhysicsConfig& cfg,bool blend) {
    auto current=world.latest();
    const auto pressure=world.stats().pressure;
    PhysicsRead previous;
    if(blend) {
        auto endpoints=world.presentation(current,.4375);
        ensure(endpoints.match==PhysicsMatch::Between,"No interval for frozen consumer");
        previous=std::move(endpoints.a);
    }
    Resources pool(d,2);
    test::Frame capture(d),later(d);
    {
        PhysicsSample unsupported;
        unsupported.buffers[Channel::Fluid]=current->buffers[Channel::Fluid];
        unsupported.buffers[Channel::Fluid].usage&=~VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        refuse([&]{FrozenPhysics bad(pool,unsupported);},"TRANSFER_SRC");
    }
    refuse([&]{FrozenPhysics bad(pool,*current,{Channel::Fluid,Channel::Fluid});},"Invalid");
    const std::initializer_list<Channel> fluid{Channel::Fluid},all{};
    FrozenPhysics frozen(pool,*current,blend?all:fluid);
    FrozenPhysics obsolete(pool,*current,fluid);
    refuse([&]{frozen.recycle();},"No physical capture");
    SpherePass pass(pool);
    const auto radius=current->state.dynamics.fluidRadius;
    std::array<ReadTicket,Channel::Count> before{},after{};
    std::array<PhysicsBinding,Channel::Count> original{};
    uint64_t bytes{};
    auto& graph=capture.graph;
    // Cancel before submission and retry. Neither the counters nor storage
    // visibility may report the unsubmitted copy as a completed capture.
    for(unsigned attempt=0;attempt<2;++attempt){
        pool.begin(graph,0);
        refuse([&]{frozen.get(Channel::Fluid);},"Unsubmitted");
        PhysicsImports high(graph,current),low(graph,previous);
        PhysicsPresentation results{};
        if(blend){
            auto state=current->state;
            k.interpolate.prepare(0,previous,current,.4375f,state);
            results=k.interpolate.schedule(graph,0,low,high);
        }
        const PhysicsBindings source{high,results,low,51};
        frozen.capture(source,PhysicsSource::Presented);
        refuse([&]{frozen.recycle();},"idle pool");
        refuse([&]{frozen.capture(source,PhysicsSource::Presented);},"Repeated");
        if(!attempt){
            pool.cancel();
            refuse([&]{frozen.recycle();},"published immutable");
            ensure(!pool.stats().copiedBytes,"Cancelled capture copied data");
            continue;
        }
        for(unsigned i=0;i<Channel::Count;++i)if(blend || i==Channel::Fluid) {
            auto b=source.get(PhysicsSource::Presented,Channel(i)).value();
            before[i]=pool.readback(b.id);
            bytes+=b.bufferBytes;
            b.id={};
            original[i]=b;
        }
        capture.submit(pool);
        refuse([&]{frozen.recycle();},"retired");
        capture.finish(pool,0);
    }
    graph.reset();
    current.reset();
    previous.reset();
    ensure(!world.stats().pinnedBytes && pool.stats().copiedBytes==bytes,
           "Captured channel was repeated or retained its producer");
    PhysicsInput input{.target=cfg.handStart,.output=PhysicsOutput::DeviceOnly};
    for(int i=0;i<16;++i)
        ensure(world.step(input).status==Commit::Published,"Frozen work blocked a producer");
    ensure(world.stats().pressure==pressure,"Slow consumer put pressure on producer");
    ensure(world.reset(cfg)==Commit::Published,"Frozen work blocked a generation change");
    for(int i=0;i<4;++i)
        ensure(world.step(input).status==Commit::Published,"Replaced producer did not resume");

    auto& consumer=later.graph;
    pool.begin(consumer,1);
    {
        auto next=world.latest();
        PhysicsImports high(consumer,next),low(consumer,previous);
        const PhysicsBindings newer{high,{},low,72};
        refuse([&]{frozen.capture(newer,PhysicsSource::Current);},"already published");
        refuse([&]{obsolete.capture(newer,PhysicsSource::Current);},"Wrong physical capture source");
        pool.cancel();
        ensure(next->state.generation!=original[Channel::Fluid].generation,"Reused world generation");
    }
    pool.begin(consumer,1);
    const auto particles=frozen.get(Channel::Fluid).value();
    pass.add(k,pool,consumer,particles,Channel::Fluid,radius);
    for(unsigned i=0;i<Channel::Count;++i){
        const auto b=frozen.get(Channel(i));
        const auto& old=original[i];
        ensure(bool(b)==bool(old.bufferBytes),"Unexpected captured channel");
        if(!b)continue;
        ensure(b->world==old.world && b->sequence==old.sequence && b->generation==old.generation &&
               b->lowerSequence==old.lowerSequence && b->displayVersion==old.displayVersion &&
               b->elementCount==old.elementCount && b->tick==old.tick && b->topology==old.topology &&
               consumer.resource(b->id).owner==Owner::Static,"Stale view after producer reset");
        after[i]=i==Channel::Fluid?pass.input:pool.readback(b->id);
    }
    later.submit(pool);
    refuse([&]{frozen.recycle();},"retired");
    later.finish(pool,1);
    pass.validate(pool,particles,Channel::Fluid,radius);
    for(unsigned i=0;i<Channel::Count;++i)if(original[i].bufferBytes){
        const auto a=pool.read(before[i]),b=pool.read(after[i]);
        ensure(a.size()==b.size() && !std::memcmp(a.data(),b.data(),a.size()),
               "Producer mutated an independent capture");
    }
    ensure(!world.stats().pinned && !pool.stats().uploadBytes &&
           pool.stats().copiedBytes==bytes && capture.submissions==1 && later.submissions==1,
           "Frozen consumer required extra transfers or retained a solver slot");
    frozen.recycle();
    refuse([&]{frozen.recycle();},"No physical capture");
    consumer.reset();
    pool.begin(consumer,1);
    {
        refuse([&]{frozen.get(Channel::Fluid);},"Unsubmitted");
        auto next=world.latest();
        PhysicsImports high(consumer,next),low(consumer,previous);
        const PhysicsBindings changed{high,{},low,91};
        refuse([&]{frozen.capture(changed,PhysicsSource::Current);},"Wrong physical capture source");
    }
    pool.cancel();
    std::cout<<"frozen_blend="<<blend<<" copied="<<bytes<<" uploads="<<pool.stats().uploadBytes
             <<" held="<<world.stats().pinnedBytes<<" readback="<<pool.stats().readbackBytes<<'\n';
}

void recycleStaticBuffers(Device& d){
    Resources memory(d,2);
    constexpr auto usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    const std::array immutable{memory.buffer(16,usage,Owner::Static),memory.buffer(16,usage,Owner::Static)};
    const std::array mixed{immutable[0],memory.buffer(16,usage,Owner::Persistent)};
    test::Frame a(d),b(d);
    auto discard=[&]{memory.recycleStatic(immutable);};
    auto begin=[&](test::Frame& frame,uint32_t slot){
        frame.graph.reset();
        memory.begin(frame.graph,slot);
    };
    auto fill=[&](uint32_t word){
        for(const auto index:immutable)memory.fill(memory.bind(index),word);
    };
    auto checkWrites=[&](Graph& graph){
        graph.compile();
        for(uint32_t i=0;i<immutable.size();++i){
            const auto id=memory.bind(immutable[i]);
            const bool barrier=std::ranges::any_of(graph.barriersBefore(i),[&](const auto& t){
                return t.id==id.index && t.hazards().writeAfterWrite &&
                       (t.dst.memory.access&VK_ACCESS_2_TRANSFER_WRITE_BIT);
            });
            ensure(!barrier,"Fully retired immutable storage retained a write dependency");
        }
    };
    auto verify=[&](test::Frame& frame,uint32_t slot,uint32_t expected){
        const std::array jobs{memory.readback(memory.bind(immutable[0])),memory.readback(memory.bind(immutable[1]))};
        frame.submit(memory);
        refuse(discard,"retired");
        frame.finish(memory,slot);
        for(const auto job:jobs){
            const auto data=memory.read(job);
            const std::array words{expected,expected,expected,expected};
            ensure(data.size()==sizeof(words) && !std::memcmp(data.data(),words.data(),sizeof(words)),
                   "Immutable publication lost bytes");
        }
    };
    refuse(discard,"published");
    begin(a,0);
    refuse(discard,"idle");
    fill(0x12345678u);
    const auto original=a.graph.resource(memory.bind(immutable[0])).buffer;
    checkWrites(a.graph);
    a.submit(memory);
    refuse(discard,"retired");
    a.finish(memory,0);
    refuse([&]{memory.recycleStatic(mixed);},"published");
    begin(b,1);
    for(const auto index:immutable)ensure(!memory.needsInitialization(index),"Rejected group partially recycled");
    verify(b,1,0x12345678u);

    discard();
    refuse(discard,"published");
    begin(a,0);
    for(const auto index:immutable)ensure(memory.needsInitialization(index),"Recycled bytes escaped as initialized");
    memory.fill(memory.bind(immutable[0]),0,0,8);
    refuse([&]{a.graph.compile();},"immutable");
    memory.cancel();
    begin(a,0);
    ensure(memory.needsInitialization(immutable[0]),"Cancelled copy published a recycled buffer");
    fill(0x87654321u);
    const auto after=a.graph.resource(memory.bind(immutable[0])).buffer;
    checkWrites(a.graph);
    ensure(after.handle==original.handle && after.identity && after.identity==original.identity,
           "Recycling replaced a backing allocation");
    a.submit(memory);
    a.finish(memory,0);
    begin(b,1);
    verify(b,1,0x87654321u);
}

#include "PhysicsCadence.inl"

void verify(Device& d) {
    Kernels kernels(d);
    auto device=physicsDevice(d);
    PhysicsConfig cfg;
    cfg.enableHand=false;
    cfg.enableProfiling=true;
    SimulationStream world(device,cfg,{.singleReaders=1,.pairReaders=1});
    for(auto n:{0u,1u,1025u,3u}) {
        cfg.bodies.clear();
        for(uint32_t i=0;i<n;++i)
            cfg.bodies.push_back({.id=17+23*i,.shape=BodyShape::Sphere,
                .position={-3.f+.2f*(i%33),2.3f,-3.f+.2f*(i/33)},.radius=.04f,.mass=.18f});
        cfg.enablePad=cfg.enableFluid=n==3;
        ensure(world.reset(cfg)==Commit::Published,"Cannot resize producer");
        PhysicsInput input{.target=cfg.handStart,.output=PhysicsOutput::DeviceOnly};
        for(int i=0;i<5;++i)ensure(world.step(input).status==Commit::Published,"Missed physical step");
        for(auto channel:{Channel::Pose,Channel::Pad,Channel::Fluid}) {
            if(channel!=Channel::Pose && !cfg.enablePad)continue;
            for(bool blend:{false,true})run(d,kernels,world,cfg,channel,blend);
        }
    }
    detached(d,kernels,world,cfg,false);
    detached(d,kernels,world,cfg,true);
}
}

int main(int argc,char** argv)try {
    const std::string_view mode=argc>1?argv[1]:"";
    cadence::Options options;
    options.trace=(argc==5 || argc==6) && std::string_view(argv[4])=="--trace";
    options.profile=options.trace || (argc==5 && std::string_view(argv[4])=="--profile");
    using cadence::Policy;
    const auto policy=mode=="--cadence-reuse"?Policy::Reuse:mode=="--cadence-frozen"?Policy::Frozen:Policy::Direct;
    const bool measure=(argc==4 || options.profile) && (policy!=Policy::Direct || mode=="--cadence-direct");
    studio::ensure(argc==1 || measure,"Expected --cadence-direct, --cadence-frozen or --cadence-reuse, body count and an output CSV");
    uint32_t count{};
    if(measure){
        const std::string_view text=argv[2];
        const auto end=text.data()+text.size();
        const auto [ptr,ec]=std::from_chars(text.data(),end,count);
        studio::ensure(ec==std::errc{} && ptr==end && count && count<=capacity,"Invalid cadence size");
    }
    if(options.trace && argc==6) {
        const std::string_view value=argv[5];
        const auto end=value.data()+value.size();
        const auto [ptr,ec]=std::from_chars(value.data(),end,options.spacing);
        studio::ensure(ec==std::errc{} && ptr==end && options.spacing>=.1f && options.spacing<=1.f,
                       "Diagnostic spacing must be between .1 and 1 metre");
    }
    studio::Device device;
    device.init({},!measure,UINT32_MAX,14);
    if(measure)cadence::measure(device,policy,count,argv[3],options);
    else {
        recycleStaticBuffers(device);
        verify(device);
        cadence::check(device);
    }
    device.destroy();
    studio::ensure(!device.validationErrors && !device.validationWarnings,"Vulkan diagnostics");
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
