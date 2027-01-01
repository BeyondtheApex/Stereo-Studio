// Real CPU palette and expression segments, two in-flight mapped uploads and
// explicit test-only downloads. The production skin graph needs no copy task.
#include "TestFrame.hpp"
#include "QueueGate.hpp"
#include "bridge/scene/SkinBatch.hpp"
#include <filesystem>
#include "gpu/graph/Transfers.hpp"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace studio;
using namespace studio::gpu;
constexpr auto flags=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
using Bytes=std::vector<std::byte>;
template<class T>void append(Bytes& to,const T& source){
    auto data=std::as_bytes(std::span(source));
    to.insert(to.end(),data.begin(),data.end());
}

struct Uploaded {
    Buffer matrices,weights;
    animation::Receipt receipt;
    Bytes reference,values;
    ReadTicket primary,secondary,expressions;
    Id id{};
    Uploaded(Device& d,const SkinLayout& plan)
        :matrices(d.buffer(plan.joints*sizeof(glm::mat4),flags,true)),
         weights(d.buffer(plan.channels*sizeof(float)+sizeof(PressurePacket),flags,true)){}
    void capture(test::Frame& f,Resources& pool,uint32_t slot,SkinLayout& plan,
                 animation::Publisher& producer,CastView cast,const PressurePacket* pressure){
        uint64_t written=42; // account for bytes already written by another task
        receipt=plan.upload(producer,cast,matrices,weights,written,pressure,71);
        ensure(receipt.version&&receipt.displayVersion==71&&receipt.paletteAllocation==matrices.identity&&
               receipt.weightAllocation==weights.identity&&receipt.palette.strideBytes==64&&
               receipt.morphs.strideBytes==4,"Invalid animation receipt");
        bool active=false;
        for(auto member:cast){
            append(reference,member.character->skinMatrices());
            append(values,member.character->morphWeights());
            auto blend=member.character->sleeveBlend();
            active|=blend.x>0||blend.y>0;
        }
        ensure(receipt.palette.bytes()==reference.size()&&receipt.morphs.bytes()==values.size(),
               "Invalid palette or shape extent");
        auto bits=2u;
        if(active){
            for(auto member:cast){
                auto blend=member.character->sleeveBlend();
                append(values,std::array{blend.x,blend.y});
            }
            bits|=1u;
        }
        if(pressure){
            bits|=4u|(uint32_t(values.size()/sizeof(float))<<8);
            append(values,std::span(pressure,1));
        }
        ensure(receipt.flags==bits&&receipt.weightBytes==values.size()&&written==42+reference.size()+values.size(),
               "Auxiliary channels or payload accounting drifted");
        auto& g=f.graph;
        pool.begin(g,slot);
        id=gpu::bind(g,"Final palette",matrices,gpu::Owner::Upload);
        auto coefficients=gpu::bind(g,"Coefficients",weights,gpu::Owner::Upload,0,receipt.weightBytes);
        primary=pool.readback(id);
        const auto& last=plan.poses.back();
        secondary=pool.readback(id,last.matrices*sizeof(glm::mat4),last.palette*sizeof(glm::mat4));
        expressions=pool.readback(coefficients);
    }
    void verify(Resources& pool){
        ensure(std::ranges::equal(pool.read(primary),reference)&&std::ranges::equal(pool.read(expressions),values),
               "Animation changed after the host task");
        auto tail=pool.read(secondary);
        ensure(tail.size()*2==reference.size()&&std::ranges::equal(tail,std::span(reference).last(tail.size())),
               "Aliased instances or second reader lost its offset");
    }
};

void check(Device& d,const std::filesystem::path& path){
    Character lead;
    lead.load(path);
    Character next=lead.instance(),other;
    other.load(path);
    const std::array roles{CastMember{&lead,0},CastMember{&next,0}};
    CastView actors=roles;
    SkinUpload batch;
    batch.plan(actors,d.props.limits);
    auto& plan=batch.layout;
    ensure(batch.imports.size()==1&&plan.morphs>0&&plan.poses.size()==2,"Expected two instances and one mesh");
    animation::Publisher source;
    Uploaded first(d,plan),second(d,plan);
    uint64_t bytes=0;
    const auto attempt=[&](CastView selection,Buffer& matrices,Buffer& weights){
        return plan.upload(source,selection,matrices,weights,bytes,nullptr,0);
    };
    test::rejects([&]{attempt(actors,first.matrices,first.weights);},"Uninstalled producer");
    source.installed(plan);
    test::rejects([&]{attempt(actors.first(1),first.matrices,first.weights);},"Missing instance");
    auto wrong=roles;
    wrong[1].character=&other;
    test::rejects([&]{attempt(wrong,first.matrices,first.weights);},"Independent same-size mesh accepted");
    wrong=roles;
    wrong[1].source=1;
    test::rejects([&]{attempt(wrong,first.matrices,first.weights);},"Changed mesh alias");
    auto small=d.buffer(first.matrices.bytes-4,flags,true);
    auto transferOnly=d.buffer(first.matrices.bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,true);
    test::rejects([&]{attempt(actors,small,first.weights);},"Short palette destination");
    test::rejects([&]{attempt(actors,transferOnly,first.weights);},"Missing storage usage");
    test::rejects([&]{attempt(actors,first.matrices,first.matrices);},"Aliased weight and matrix storage");
    Buffer missing;
    test::rejects([&]{attempt(actors,first.matrices,missing);},"Missing shape destination");
    ensure(!bytes,"Rejected writes were charged");
    bool seen=false;
    struct Abort {};
    try{
        source.publish(plan,actors,71,[&](const animation::Sample& s,const auto&)->animation::Receipt{
            ensure(s.palette.segments.size()==2&&s.morphs.segments.size()==2,"Missing host records");
            for(size_t i=0;i<actors.size();++i){
                auto& actor=*actors[i].character;
                ensure(s.palette.segments[i].rows.data()==actor.skinMatrices().data()&&
                       s.morphs.segments[i].rows.data()==actor.morphWeights().data(),"Host intermediate copy");
            }
            seen=true;
            throw Abort{};
        });
    }catch(const Abort&){}
    ensure(seen,"Skipped publication validation");

    auto pose=[](Character& actor,float x,float weight){
        CharacterPose p;
        p.feet.x=x;
        p.rightWeight=1;
        p.rightTarget={x-.52f,1.96f,.21f};
        std::vector<float> values(actor.morphWeights().size(),weight);
        p.morphValues=values;
        actor.update(p);
    };
    pose(lead,0,.23f);pose(next,1,.42f);
    PressurePacket pressure{};
    pressure.sphere.w=.07f;pressure.profile.y=.85f;
    Resources pool(d,2);
    test::QueueGate gate(d);
    test::Frame a(d),b(d);
    first.capture(a,pool,0,plan,source,actors,&pressure);
    auto v=first.receipt.version;
    ensure(v.sequence==1&&v.generation==1,"Failed upload consumed a publication");
    try{
        a.submit(pool,gate.handle);
        ensure(!pool.retire(0),"A blocked submission retired");
        test::rejects([&]{pool.read(first.primary);},"Observed a blocked output");
        pose(lead,2,.89f);pose(next,3,.93f);
        second.capture(b,pool,1,plan,source,actors,nullptr);
        auto w=second.receipt.version;
        ensure(w.world==v.world&&w.generation==v.generation&&w.sequence==v.sequence+1&&
               first.reference!=second.reference&&first.values!=second.values,
               "Repeated display ID hid a different animation sample");
        b.submit(pool);
        pose(lead,4,.02f);pose(next,5,.04f);
    }catch(...){gate.signal();throw;}
    gate.signal();
    a.finish(pool,0);b.finish(pool,1);
    first.verify(pool);second.verify(pool);
    ensure(a.submissions==1&&b.submissions==1&&!pool.stats().uploadBytes&&!pool.stats().copiedBytes,
           "Unexpected intermediate upload or device copy");
    a.graph.reset();
    test::rejects([&]{(void)a.graph.resource(first.id);},"Graph ID survived reset");
    source.installed(plan);
    auto replaced=attempt(actors,first.matrices,first.weights);
    ensure(replaced.version.world==v.world&&replaced.version.generation==2&&replaced.version.sequence==3&&
           replaced.paletteAllocation==first.receipt.paletteAllocation,"Same buffer was mistaken for an old publication");
    animation::Publisher foreign;
    foreign.installed(plan);
    auto remote=plan.upload(foreign,actors,first.matrices,first.weights,bytes,nullptr,71);
    ensure(remote.version.world!=v.world,"Producer identities overlap");

    Character plain;
    plain.load(path,{.loadExpressionProfile=false,.stabilizeSleeves=false});
    const std::array single{CastMember{&plain,0}};
    SkinUpload bare;
    bare.plan(single,d.props.limits);
    ensure(!bare.layout.channels,"Expected a rig without auxiliary channels");
    source.installed(bare.layout);
    test::rejects([&]{attempt(actors,first.matrices,first.weights);},"Obsolete layout accepted");
    auto one=d.buffer(bare.layout.joints*sizeof(glm::mat4),flags,true);
    auto empty=bare.layout.upload(source,single,one,missing,bytes,nullptr,72);
    ensure(!empty.morphs.count&&!empty.weightBytes&&!empty.weightAllocation&&!empty.flags,"Spurious morph storage");
    std::cout<<"verified matrices="<<first.receipt.palette.count<<" shapes="<<first.receipt.morphs.count
             <<" weight_bytes="<<first.receipt.weightBytes<<" submissions="<<a.submissions+b.submissions<<'\n';
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==2,"Missing test character");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    check(device,argv[1]);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Unexpected Vulkan diagnostic");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
