// Read back only in this validation executable. A/B endpoint bytes come
// from the same Vulkan graph as the GPU result, independent of host poses.
#include "bridge/SamplePass.hpp"
#include "bridge/PhysicsDevice.hpp"
#include "bridge/PhysicsBindings.hpp"
#include "bridge/SceneSources.hpp"
#include "gpu/graph/Transfers.hpp"
#include "../../shaders/poseLayout.slangh"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <future>
#include <glm/gtc/quaternion.hpp>
#include <iostream>
#include <limits>
#include <string_view>

namespace {
using studio::bridge::PhysicsBindings;
using studio::bridge::PhysicsImports;
using studio::bridge::PhysicsSource;
using studio::bridge::SamplePass;
using studio::bridge::SceneSources;
using studio::bridge::physicsDevice;
using namespace studio;
using namespace studio::gpu;
using Channel=PhysicsSample::Buffer;
using Result=PhysicsCommitStatus;

template<class Op> void rejects(Op op,std::string_view text) {
    try{op();}
    catch(const std::exception& error){
        if(std::string_view(error.what()).find(text)!=std::string_view::npos)return;
        throw;
    }
    throw std::runtime_error("Expected rejection containing "+std::string(text));
}

// Readers bind exactly the bytes that the native interpolation task uses.
// A second request in the same recording must refer to the same resource.
Id audit(const PhysicsBindings& bindings,PhysicsSource source,Channel channel,
         const PhysicsSample& sample,Id expected,uint64_t prior,uint64_t displayVersion) {
    const auto result=bindings.get(source,channel);
    if(!expected){
        ensure(!result,"Unexpected channel");
        return {};
    }
    const auto same=[&](const auto& r){
        return r && r->id.index==expected.index && r->id.epoch==expected.epoch;
    };
    ensure(same(result) && same(bindings.get(source,channel)) &&
           result->world==sample.world && result->generation==sample.state.generation &&
           result->tick==sample.state.tick && result->sequence==sample.sequence &&
           result->topology==sample.state.topology &&
           result->lowerSequence==prior && result->displayVersion==displayVersion,
           "Physical graph binding lost its publication identity");
    const auto& shape=sample.state.dynamics;
    const bool pose=channel==Channel::Pose;
    const auto number=pose?sample.state.gpu.bodyCount:channel==Channel::Pad?
                      shape.padRows*shape.padColumns:shape.fluidCount;
    const auto stride=pose?uint32_t(STUDIO_POSE_STRIDE):uint32_t(sizeof(glm::vec4));
    ensure(result->bufferBytes==sample.buffers[channel].bytes &&
           result->firstByte==(pose?STUDIO_POSE_EXTRA:0) &&
           result->elementCount==number && result->strideBytes==stride &&
           result->byteLength==uint64_t(number)*stride &&
           result->statusByte==(pose?STUDIO_POSE_STATUS:UINT32_MAX) &&
           result->handByte==(pose&&sample.handEnabled?0:UINT32_MAX) &&
           result->propByte==(pose&&sample.propEnabled?STUDIO_POSE_STRIDE:UINT32_MAX),
           "Physical graph binding changed a device byte range");
    return result->id;
}

void rawInputs(Graph& graph,PhysicsRead sample,const PhysicsRead& other) {
    graph.reset();
    PhysicsRead none;
    PhysicsImports current(graph,sample),missing(graph,none),foreign(graph,other);
    constexpr uint64_t version=0x100000010ull;
    PhysicsBindings raw{current,{},missing,version},empty{missing,{},missing,version};
    PhysicsBindings mixed{current,{},foreign,version};
    ensure(!empty.get(PhysicsSource::Current,Channel::Pose) &&
           !raw.get(PhysicsSource::Previous,Channel::Pose),"Unexpected previous publication");
    rejects([&]{mixed.get(PhysicsSource::Previous,Channel::Pose);},"Unrelated");
    rejects([&]{mixed.get(PhysicsSource::Presented,Channel::Pose);},"Unrelated");
    rejects([&]{raw.get(PhysicsSource(255),Channel::Pose);},"Unknown");
    rejects([&]{raw.get(PhysicsSource::Current,Channel::Count);},"Unknown");
    for(unsigned i=0;i<Channel::Count;++i) {
        const auto channel=Channel(i);
        const auto source=raw.get(PhysicsSource::Current,channel);
        ensure(bool(source)==bool(sample->buffers[i].buffer),"Incorrect channel presence");
        const auto id=source?source->id:Id{};
        audit(raw,PhysicsSource::Current,channel,*sample,id,0,version);
        audit(raw,PhysicsSource::Presented,channel,*sample,id,0,version);
        if(source)ensure(graph.resource(id).buffer.handle==sample->buffers[i].buffer,
                         "Wrong device range for raw display");
    }
    auto keep=sample;
    sample=other;
    rejects([&]{raw.get(PhysicsSource::Presented,Channel::Pose);},"replaced");
    sample.reset();
    rejects([&]{raw.get(PhysicsSource::Current,Channel::Pose);},"Missing");
    sample=keep;
    graph.reset();
    rejects([&]{raw.get(PhysicsSource::Current,Channel::Pose);},"stale");
    rejects([&]{foreign.channel("Never imported before graph reset",Channel::Pose);},"stale");
}

struct Report {
    uint32_t pairs{},poses{},points{},rotating{},moving{},channels{};
    float peak{};
    void check(float delta) {
        ensure(std::isfinite(delta) && delta<4.e-5f,"Wrong GPU presentation value");
        peak=std::max(peak,delta);
    }
};

template<class T> T read(const Buffer& src,size_t offset) {
    ensure(offset+sizeof(T)<=src.bytes,"Overflow in interpolation readback");
    T value;
    std::memcpy(&value,static_cast<const char*>(src.mapped)+offset,sizeof(value));
    return value;
}

struct Downloads {
    Buffer a,b,out;
    void attach(Device& vk,Graph& g,Id input,Buffer& dst) {
        const auto src=g.resources()[input.index].buffer;
        dst=vk.buffer(src.bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
        const auto id=gpu::bind(g,"Test staging",dst,Owner::Readback);
        g.task("Test copy",Kind::Copy,{{input,Use::CopySrc},{id,Use::CopyDst}},
            [src,buffer=dst.handle](VkCommandBuffer cmd){
                VkBufferCopy copy{src.offset,0,src.bytes};
                vkCmdCopyBuffer(cmd,src.handle,buffer,1,&copy);
            });
        g.task("Read test result",Kind::Copy,{{id,Use::HostRead}},[](VkCommandBuffer){});
    }
    void validate(Report& report,Channel channel,const PhysicsConfig& cfg,float t) {
        for(auto* bfr:{&a,&b,&out})bfr->invalidate();
        ensure(a.bytes==b.bytes && b.bytes==out.bytes,"Result length changed");
        report.channels|=1u<<channel;
        if(channel==Channel::Pose) {
            for(auto* bfr:{&a,&b,&out})
                ensure(read<uint32_t>(*bfr,STUDIO_POSE_STATUS)==0,"Invalid transform status");
            for(size_t i=STUDIO_POSE_STATUS;i<STUDIO_POSE_EXTRA;i+=4)
                ensure(read<uint32_t>(out,i)==0,"Presentation invented velocity data");
            const auto n=2+(a.bytes-STUDIO_POSE_EXTRA)/STUDIO_POSE_STRIDE;
            for(size_t i=0;i<n;++i) {
                if((!i && !cfg.enableHand) || (i==1 && !cfg.enableProp))continue;
                const auto offset=i<2?i*STUDIO_POSE_STRIDE:STUDIO_POSE_EXTRA+(i-2)*STUDIO_POSE_STRIDE;
                const auto q=[&](const Buffer& src){
                    const auto v=read<glm::vec4>(src,offset);
                    return glm::quat(v.w,v.x,v.y,v.z);
                };
                const auto p=[&](const Buffer& src){return read<glm::vec3>(src,offset+STUDIO_POSE_XYZ);};
                const auto qa=q(a),qb=q(b),result=q(out);
                const auto reference=glm::normalize(glm::slerp(qa,qb,t));
                report.check(std::abs(glm::length(result)-1.f));
                report.check(std::min(glm::length(reference-result),glm::length(reference+result)));
                report.check(glm::length(glm::mix(p(a),p(b),t)-p(out)));
                ++report.poses;
                report.rotating+=std::abs(glm::dot(qa,qb))<.99999f;
            }
        } else {
            for(size_t i=0;i<a.bytes;i+=sizeof(glm::vec4)) {
                const glm::vec3 x=read<glm::vec3>(a,i),y=read<glm::vec3>(b,i);
                report.check(glm::length(glm::mix(x,y,t)-read<glm::vec3>(out,i)));
                ensure(read<uint32_t>(out,i+12)==read<uint32_t>(b,i+12),"Changed inverse mass");
                ++report.points;
                report.moving+=glm::length(y-x)>1.e-6f;
            }
        }
    }
};

void proof(Device& vk,Graph& g,SamplePass& kernel,const PhysicsBracket& pair,
           const PhysicsConfig& cfg,Report& report) {
    ensure(pair.match==PhysicsMatch::Between,"Expected a continuous interval");
    const auto slot=report.pairs%2;
    const auto& a=pair.a;
    const auto& b=pair.b;
    const auto t=float(pair.alpha);
    auto state=b->state;
    g.reset();
    rejects([&]{kernel.prepare(slot,a,b,1.f,state);},"fraction");
    rejects([&]{kernel.prepare(slot,a,b,std::numeric_limits<float>::quiet_NaN(),state);},"fraction");
    rejects([&]{kernel.prepare(slot,b,a,t,state);},"Mismatched");
    ++state.tick;
    rejects([&]{kernel.prepare(slot,a,b,t,state);},"Mismatched");
    state=b->state;
    kernel.prepare(slot,a,b,t,state);
    ensure(!b->owns(state),"Result overwrote a simulation buffer");
    PhysicsImports low(g,a),high(g,b);
    rejects([&]{kernel.schedule(g,slot,high,low);},"Stale");
    const auto output=kernel.schedule(g,slot,low,high);
    ensure(g.tasks().size()==1 && g.tasks().front().kind==Kind::Compute,
           "Expected exactly one interpolation task");
    const uint64_t version=0x100000002ull+report.pairs;
    PhysicsBindings external{high,output,low,version};
    const auto uses=g.bindings(g.tasks().front());
    const std::vector<Binding> bindings(uses.begin(),uses.end());
    const VkBuffer destinations[]={state.gpu.buffer,state.dynamics.pad.buffer,state.dynamics.fluid.buffer};
    std::array<Downloads,3> copies;
    size_t k=0;
    for(size_t i=0;i<copies.size();++i) {
        ensure(bool(output[i])==bool(destinations[i]),"Channel presence mismatch");
        const auto channel=Channel(i);
        if(!output[i]) {
            for(auto source:{PhysicsSource::Current,PhysicsSource::Previous,PhysicsSource::Presented})
                ensure(!external.get(source,channel),"Nonexistent channel was bound");
            continue;
        }
        const auto u=bindings.at(k++),v=bindings.at(k++),w=bindings.at(k++);
        const auto resources=g.resources();
        ensure(resources[u.resource.index].buffer.handle==a->buffers[i].buffer &&
               resources[u.resource.index].producer.version==a->sequence &&
               resources[u.resource.index].producer.origin==a->world &&
               resources[u.resource.index].producer.generation==a->state.generation &&
               low.channel("Repeated low",i).index==u.resource.index &&
               resources[v.resource.index].buffer.handle==b->buffers[i].buffer &&
               resources[v.resource.index].producer.version==b->sequence &&
               resources[v.resource.index].producer.origin==b->world &&
               resources[v.resource.index].producer.generation==b->state.generation &&
               high.channel("Repeated high",i).index==v.resource.index &&
               resources[w.resource.index].buffer.handle==destinations[i] &&
               resources[w.resource.index].buffer.identity &&
               resources[w.resource.index].owner==Owner::Slot && w.resource.index==output[i].index &&
               u.use==Use::StorageRead && v.use==Use::StorageRead && w.use==Use::StorageWrite,
               "Declared resources do not match interpolation descriptors");
        auto& io=copies[i];
        const auto x=audit(external,PhysicsSource::Previous,channel,*a,u.resource,0,version);
        const auto y=audit(external,PhysicsSource::Current,channel,*b,v.resource,0,version);
        const auto z=audit(external,PhysicsSource::Presented,channel,*b,w.resource,a->sequence,version);
        ensure(resources.size()==g.resources().size(),"Duplicate physical import");
        io.attach(vk,g,x,io.a);
        io.attach(vk,g,y,io.b);
        io.attach(vk,g,z,io.out);
    }
    ensure(k && k==bindings.size(),"Extra resource");
    g.compile();
    vk.immediate([&](VkCommandBuffer cmd){g.record(cmd);});
    g.submitted(g.generation());
    for(uint32_t i=0;i<copies.size();++i)
        if(output[i])copies[i].validate(report,Channel(i),cfg,t);
    ++report.pairs;
}

void advance(SimulationStream& world,const PhysicsConfig& cfg,uint32_t count) {
    BodyLoad change{7,{.04f,-.6f,.52f},{.8f,.15f,.1f}};
    PhysicsInput input{.target=cfg.handStart};
    if(!cfg.bodies.empty())input.loads=std::span(&change,1u);
    if(!cfg.enableHand)input.output=PhysicsOutput::DeviceOnly;
    for(uint32_t i=0;i<count;++i)
        ensure(world.step(input).status==Result::Published,"Failed to publish interval");
}

void run(Device& vk) {
    Graph graph({vk.dev,vk.queue,vk.family});
    SamplePass kernel(vk,2,compute::TemporalAsset::preset());
    Report report{};
    auto device=physicsDevice(vk);
    const PhysicsStreamLimits limits{.singleReaders=0,.pairReaders=2};
    PhysicsConfig cfg;
    cfg.bodies={{.id=7,.position={-.34f,1.55f,.32f},.mass=.31f},
                {.id=8,.position={-.46f,1.62f,.52f},.mass=.24f}};
    cfg.propStart.y+=.25f; // free fall, no contact edge during sampling
    SimulationStream direct(device,cfg,limits);
    PhysicsConfig other=cfg;
    other.backend=PhysicsBackend::Cpu;
    SimulationStream cpu(direct,other,limits);
    auto cpuWork=std::async(std::launch::async,[&]{advance(cpu,other,9);});
    advance(direct,cfg,9);
    cpuWork.get();
    auto first=direct.presentation(direct.latest(),.25);
    auto second=cpu.presentation(cpu.latest(),.25);
    ensure(first.match==PhysicsMatch::Between && second.match==PhysicsMatch::Between,
           "Independent worlds have no usable interval");
    rawInputs(graph,first.b,second.b);
    auto state=first.b->state;
    kernel.prepare(0,first.a,first.b,.25f,state);
    PhysicsImports otherA(graph,second.a),otherB(graph,second.b);
    rejects([&]{kernel.schedule(graph,0,otherA,otherB);},"Stale");
    rejects([&]{kernel.prepare(0,second.a,first.b,.25f,state);},"Mismatched");
    // Both worlds have the same active buffer sizes and share one graph.
    // Owner, size and graph epoch alone cannot authenticate a presentation.
    PhysicsImports firstA(graph,first.a),firstB(graph,first.b);
    const auto original=kernel.schedule(graph,0,firstA,firstB);
    auto alternate=second.b->state;
    kernel.prepare(1,second.a,second.b,.25f,alternate);
    const auto twin=kernel.schedule(graph,1,otherA,otherB);
    const PhysicsBindings local{firstB,original,firstA,1},remote{otherB,twin,otherA,1};
    audit(local,PhysicsSource::Presented,Channel::Pose,*first.b,original[0],first.a->sequence,1);
    audit(remote,PhysicsSource::Presented,Channel::Pose,*second.b,twin[0],second.a->sequence,1);
    const PhysicsBindings switched{otherB,original,otherA,1};
    rejects([&]{switched.get(PhysicsSource::Presented,Channel::Pose);},"presentation");
    PhysicsRead blank;
    PhysicsImports noPrevious(graph,blank);
    const PhysicsBindings missing{firstB,original,noPrevious,1};
    rejects([&]{missing.get(PhysicsSource::Presented,Channel::Pose);},"presentation");
    vk.immediate([&](VkCommandBuffer cmd){graph.record(cmd);});
    graph.submitted(graph.generation());
    // Multiple samples of the same display can hold identical endpoints.
    // Only the transformed port gets a new revision. The source is shared.
    {
        SceneSources scene;
        const auto& rigid=contract::sources::rigid;
        const auto raw=scene.catalog.resolve(rigid.source,rigid.format);
        const auto out=scene.catalog.resolve(std::string(rigid.source)+".presented",rigid.format);
        const auto plan=scene.compile(std::array{raw,out});
        resources::Version prior{};
        for(float phase:{.25f,.75f}){
            graph.reset();
            PhysicsImports a(graph,first.a),b(graph,first.b);
            const PhysicsBindings expired{b,original,a,42};
            rejects([&]{expired.get(PhysicsSource::Presented,Channel::Pose);},"presentation");
            const PhysicsBindings history{b,{},a,42};
            const auto direct=history.get(PhysicsSource::Current,Channel::Pose).value();
            const auto alias=history.get(PhysicsSource::Presented,Channel::Pose).value();
            ensure(alias.id.index==direct.id.index&&alias.id.epoch==direct.id.epoch&&alias.revision==0&&!alias.lowerSequence&&
                   history.get(PhysicsSource::Previous,Channel::Pose)->id.index!=direct.id.index,
                   "Independent history reader changed the presentation");
            auto s=first.b->state;
            kernel.prepare(0,first.a,first.b,phase,s);
            auto result=kernel.schedule(graph,0,a,b);
            ensure(result.groups()>0&&result.descriptorUpdates()==0,
                   "Stable endpoints or phase-only change rewrote descriptors");
            PhysicsBindings input{b,result,a,42};
            scene.publish(graph,plan,input,animation::Receipt{.displayVersion=42},42,{},{});
            const auto& source=scene.catalog.read(graph,raw);
            const auto& sample=scene.catalog.read(graph,out);
            ensure(source.version==resources::Version{first.b->world,first.b->state.generation,first.b->sequence} &&
                   sample.version.sequence==source.version.sequence && sample.version.revision!=0 &&
                   sample.version!=prior && sample.displayVersion==42 &&
                   sample.lowerSequence==first.a->sequence,"Derived output lost its identity");
            prior=sample.version;
            vk.immediate([&](VkCommandBuffer cmd){graph.record(cmd);});
            graph.submitted(graph.generation());
        }
    }
    advance(direct,cfg,1);
    auto later=direct.presentation(direct.latest(),.25);
    PhysicsImports laterA(graph,later.a),laterB(graph,later.b);
    const PhysicsBindings stale{laterB,original,laterA,2};
    rejects([&]{stale.get(PhysicsSource::Presented,Channel::Pose);},"presentation");
    later={};
    for(double t:{0.,.125,.5,.875,.99999}) {
        proof(vk,graph,kernel,direct.presentation(direct.latest(),t),cfg,report);
        proof(vk,graph,kernel,cpu.presentation(cpu.latest(),t),other,report);
    }
    first={};second={};
    // Exercise DeviceOnly publication and missing descriptor channels.
    cfg.enableHand=cfg.enableProp=false;
    for(unsigned mask:{0u,1u,2u,3u}) {
        cfg.enablePad=(mask&1u)!=0;
        cfg.enableFluid=(mask&2u)!=0;
        if(mask==2)cfg.bodies.clear(); // no rigid payload
        if(mask==3)cfg.bodies=other.bodies;
        ensure(direct.reset(cfg)==Result::Published,"World reconfiguration blocked");
        advance(direct,cfg,8);
        for(double t:{0.,.375,.8}){
            proof(vk,graph,kernel,direct.presentation(direct.latest(),t),cfg,report);
            advance(direct,cfg,1);
        }
    }
    ensure(report.pairs==22 && report.channels==7 && report.rotating>0 && report.moving>0 &&
           !direct.solver().metrics().errors && !cpu.solver().metrics().errors,"Incomplete coverage");
    std::cout<<"pairs="<<report.pairs<<" bodies="<<report.poses
             <<" rotating="<<report.rotating<<" points="<<report.points
             <<" moving="<<report.moving<<" max_error="<<report.peak<<'\n';
    // Non-multiple of the compute group size. Sparse external IDs are not
    // packed indices. The same task must handle all rows in one dispatch.
    cfg.enablePad=cfg.enableFluid=false;
    cfg.enableProp=cfg.enableProfiling=true;
    cfg.bodies.clear();
    constexpr uint32_t bodyCount=1025;
    for(uint32_t i=0;i<bodyCount;++i)
        cfg.bodies.push_back({.id=7+31*i,.position={-3.f+.20f*(i%33),2.1f,-3.f+.20f*(i/33)},.mass=.31f});
    ensure(direct.reset(cfg)==Result::Published,"Large test configuration blocked");
    advance(direct,cfg,4);
    auto large=direct.presentation(direct.latest(),.625);
    ensure(large.match==PhysicsMatch::Between && large.b->state.output==PhysicsOutput::DeviceOnly &&
           !large.b->hasPose(cfg.bodies.back().id) && !large.b->propValid() &&
           large.b->propEnabled && !large.b->bodyState(propBody) &&
           large.b->state.gpu.bodyCount==bodyCount,"Unexpected large publication layout");
    rawInputs(graph,large.b,cpu.latest());
    Report batch{};
    proof(vk,graph,kernel,large,cfg,batch);
    const auto stats=direct.solver().metrics();
    ensure(batch.poses==bodyCount+1 && batch.channels==1 && !stats.bodyReadbacks && !stats.errors,
           "Device-only batch missing rows or using host fallback");
    std::cout<<"large="<<batch.poses<<" packed_bytes="<<large.b->state.gpu.bytes
             <<" reads="<<stats.bodyReadbacks<<" max_error="<<batch.peak<<'\n';
}
}
int main()try{
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    run(device);
    device.destroy();
    studio::ensure(!device.validationErrors && !device.validationWarnings,"Vulkan diagnostics");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
