// Copy back only in this contract test. Production Skin consumes the same
// graph slot directly, after one device-side write from the authored kernel.
#include "runtime/StudioSource.hpp"
#include "JointFrames.hpp"
#include "../gpu/TestFrame.hpp"
#include "../gpu/ExternalWriter.hpp"
#include "contracts/generated/Native.hpp"
#include "bridge/compute/Execution.hpp"
#include "bridge/SceneSources.hpp"
#include "bridge/RecordInputs.hpp"
#include "runtime/Session.hpp"
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <iostream>

namespace {
using studio::bridge::SceneSources;
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using namespace tracker;
using Json=nlohmann::json;
using Matrix=glm::mat4;

void describe(){
    std::cout<<Json{{"source",source},{"format",format},{"stride",sizeof(Row)},
        {"id",offsetof(Row,id)},{"valid",offsetof(Row,valid)},
        {"position",offsetof(Row,p)},{"rotation",offsetof(Row,q)}}.dump()<<'\n';
}

// Three independent ready allocations at nonzero offsets in a separate
// process. Neither the Python broker nor the player receives any row bytes.
void share(Device& d){
    std::vector<std::unique_ptr<test::ExternalWriter>> senders;
    std::vector<interop::Handles> references;
    for(auto kind:{Pair,Reverse,Turn}){
        auto& writer=*senders.emplace_back(std::make_unique<test::ExternalWriter>(d,uint32_t(sizeof(tracker::Frame))));
        auto& handles=references.emplace_back(writer.link->exportHandles());
        const auto info=native::pack(writer.link->description());
        tracker::Frame rows{};
        rows[0]=rows[1]={41,1,{0,0,0},{1,2,3,4}}; // out-of-range sentinels
        sample(rows.data()+2,kind);
        writer.send(std::as_bytes(std::span(rows)),1);
        writer.finish();
        constexpr char hex[]="0123456789abcdef";
        std::cout<<"INFO ";
        for(auto b:std::as_bytes(std::span{&info,1})){
            const auto n=std::to_integer<unsigned>(b);
            std::cout<<hex[n>>4]<<hex[n&15];
        }
        std::cout<<"\nHANDLES";
        for(auto h:handles.values)std::cout<<' '<<uintptr_t(h);
        std::cout<<std::endl;
    }
    for(auto& w:senders)STUDIO_VK(w->link->returned(1).wait(d.dev,45'000'000'000));
    std::cout<<"returned=3"<<std::endl;
}

// CPU oracle: linear search over the original, unordered records and
// explicit double-precision affine matrices. No GPU lookup tables, packed
// calibration, slot offsets or quaternion helpers are shared.
Matrix corrected(const Matrix& m,const Character& actor,size_t index,bool lead,
                 std::span<const Row> rows,bool mirror){
    const auto skin=Animation::skinSlot(actor,index);
    uint32_t id{};
    if(skin.name=="Head")id=lead?41:0xfd129ef0;
    else if(skin.name==(lead?"LeftArm":"RightHand"))id=7;
    else return m;
    const Row* matched{};
    for(auto& r:rows)if(r.id==id){
        if(matched)return m;
        matched=&r;
    }
    if(!matched||matched->valid!=1)return m;
    for(auto p:matched->p)if(!std::isfinite(p))return m;
    const auto& q=matched->q;
    glm::dquat rotation(q[3],q[0],q[1],q[2]);
    if(!(glm::length(rotation)>1e-6&&glm::length(rotation)<1e6))return m;
    const auto initial=lead?glm::dquat(0,0,0,1):glm::dquat(0,0,1,0);
    const auto origin=lead?glm::dvec3(10,20,30):glm::dvec3(-30,15,10);
    glm::dmat4 basis(1);
    basis[1]={0,0,mirror?1.:-1.,0};basis[2]={0,1,0,0};
    const auto turn=basis*glm::mat4_cast(glm::normalize(rotation))*glm::inverse(glm::mat4_cast(initial))*
                    glm::inverse(basis);
    const auto& pos=matched->p;
    const auto shift=glm::dmat3(basis)*(glm::dvec3(pos[0],pos[1],pos[2])-origin)*.01;
    const glm::dmat4 base(m);
    const auto p=glm::dvec3(base*glm::dvec4(skin.pivot,1));
    const glm::dmat4 unit(1);
    return Matrix(glm::translate(unit,p+shift)*turn*glm::translate(unit,-p)*base);
}

void matrices(Device& d,Session& session,const fs::path& ir,bool mirror){
    auto spec=session.eval.graph.compute->plan();
    const wire::BufferRegion target=spec.palette->source;
    spec.readbacks.emplace().push_back({"palette",target});
    Asset asset(std::move(spec),ir);
    SceneSources sources;
    bridge::RecordInputs records;
    resources::RecordSource sensor{source,format,sizeof(Row),capacity};
    records.install(sources.catalog,std::span(&sensor,1));
    Execution exec(d,asset,Frames,&sources.catalog);
    exec.prepare(d);
    auto inputs=records.compile(d,exec.ports(),Frames);
    ensure(inputs.requested.size()==1&&inputs.requested.front()==0,"Duplicated raw joint lease");
    const auto port=sources.catalog.resolve(contract::sources::skinPalette.source,contract::sources::skinPalette.format);
    const auto members=session.cast.members;
    ensure(members.size()==2,"Expected two independent actors");
    const auto n=target.bytes/sizeof(Matrix);
    std::array<size_t,2> imported{};
    for(size_t i=0;i<2;++i)imported[i]=Animation::inspect(*members[i].character).at("skinSlots").get<size_t>();
    std::vector<Matrix> base(n),actual(n);
    auto palette=d.buffer(target.bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,true);
    test::Frame frame(d);
    auto& g=frame.graph;
    tracker::Frame payload{};
    unsigned checked{},changed{},off{},step{};
    float error{};
    for(auto pose:{Empty,Pair,Reverse,Invalid,Turn,Missing,Single,Empty,Turn}){
        const auto count=sample(payload.data(),pose);
        const uint32_t slot=step%Frames;
        const uint64_t sequence=++step;
        size_t offset=0;
        for(auto& m:members)for(const auto& j:m.character->skinMatrices()){
            auto transform=glm::rotate(Matrix(1),float(.1*step),glm::normalize(glm::vec3(1,-2,3)));
            transform[0]*=1.25f; transform[2]+=.06f*transform[0];
            base.at(offset++)=transform*j;
        }
        ensure(offset==n,"Wrong palette size");
        palette.write(base.data(),target.bytes);
        auto view=std::span(payload).first(count);
        resources::RecordView raw{0,{5,1,sequence},{0,sizeof(Row),count},std::as_bytes(view),int64_t(step)};
        resources::Records packet{5,1,sequence,std::span(&raw,1)};
        if(step==2){
            raw.data=raw.data.first(raw.data.size()-1);
            test::rejects([&]{inputs.upload(slot,sequence,packet);},"Truncated joint record");
            raw.data=std::as_bytes(view);
            raw.version.generation=2;
            test::rejects([&]{inputs.upload(slot,sequence,packet);},"Stale generation");
            raw.version.generation=1;
        }
        inputs.upload(slot,sequence,packet);
        auto add=[&]{
            g.reset();
            auto id=gpu::bind(g,"animation",palette,gpu::Owner::Upload);
            sources.catalog.publish(g,port,{id,{1,1,sequence},{0,sizeof(Matrix),uint32_t(n)}});
            exec.add(g,slot,true,&sources.catalog,{},[&](Resources& pool){inputs.publish(g,sources.catalog,slot,&pool);});
        };
        if(step==1||step==5){add();g.compile();exec.cancel();}
        add();
        frame.submit(exec);
        frame.finish(exec,slot);
        const auto bytes=exec.result(slot,0);
        ensure(bytes.size()==target.bytes,"Incorrect diagnostic transfer size");
        std::memcpy(actual.data(),bytes.data(),bytes.size());
        offset=0;
        for(size_t i=0;i<members.size();++i){
            const auto& actor=*members[i].character;
            for(size_t j=0;j<actor.skinMatrices().size();++j,++offset){
                const auto& m=base[offset];
                const auto expected=j<imported[i]?corrected(m,actor,j,i==0,view,mirror):m;
                if(expected==m){
                    ++off;
                    ensure(!std::memcmp(&m,&actual[offset],sizeof(m)),"Fallback changed animated matrix");
                }else ++changed;
                for(int x=0;x<4;++x)for(int y=0;y<4;++y){
                    const auto delta=std::abs(expected[x][y]-actual[offset][x][y]);
                    ensure(delta<=2e-5f,"Sensor-space conversion mismatch at matrix "+std::to_string(offset));
                    error=std::max(error,delta);
                }
                ++checked;
            }
        }
    }
    ensure(changed==13&&frame.submissions==step&&exec.stats().readbackBytes==step*target.bytes,
           "Unexpected matrix control or submission count");
    std::cout<<"matrix_checks="<<checked<<" changed="<<changed<<" exact_fallback="<<off
             <<" max_error="<<error<<" mirror="<<mirror<<" cancelled=2 submissions="<<step<<'\n';
}

void check(Device& d,const fs::path& bin,const fs::path& ir,const fs::path& dll,bool mirror,const fs::path& camera){
    Options o;
    o.validate=o.noCapture=true;
    o.simulation=wire::SimulationMode::Fixed;o.parallel=false;
    o.rate=120;o.fps=90;
    o.app=bin;o.spv=bin/"spv";o.ir=ir;o.extent={320,180};o.shadow=256;
    Jobs jobs(0);
    std::vector<RenderTiming> retired;
    SceneRenderer renderer(d,o.extent,o.shadow);
    Session s(d,renderer,o,jobs,{},{},std::span(&dll,1));
    Buffer immediate,delayed,ordinary;
    bool keepPending=false;
    auto render=[&](uint32_t i,FreezeCamera* freeze=nullptr,Buffer* read=nullptr,FrozenRead replay={}){
        const auto slot=i%Frames;
        ensure(renderer.begin(slot),"Frame unavailable");
        Inputs input;
        const double t=input.desktop.timestamp=double(i)/o.fps;
        FrameCost costs;
        auto m=s.pipeline.begin(i,&costs);
        m.sampleSeconds=m.displaySeconds=t;m.presentation=i;
        auto draw=s.frame(StepWindow::sample(t,o.rate),input,m,16.f/9.f,nullptr);
        const auto prior=d.latest();
        ReadRequest request;request.version=draw.version;
        request.id=i;request.seconds=t;request.options=s.eval.scene.output;
        if(freeze)request.freeze={freeze,1};
        request.replay=replay;
        OutputRead target{1,read};
        if(read)request.outputs={&target,1};
        s.submit(m,{},input,{slot,draw,{},request});
        if(!keepPending)renderer.flush();
        ensure(d.latest()==prior+1,"Unexpected submission for palette");
        if(!read&&!keepPending)ensure(renderer.lastTiming().views==2&&renderer.lastTiming().readbackBytes==0,
                        "Expected only stereo with no diagnostic transfer");
    };
    render(0);render(1);
    matrices(d,s,ir,mirror);
    if(!mirror)return;
    const auto world=s.activeWorld,epoch=s.epoch;
    const auto installed=s.eval.graph.compute;
    unsigned failed{};
    auto reject=[&](auto alter,std::string_view message){
        auto document=StudioSource::exportDocument(s.program);
        alter(document["compute"]);
        try{s.open(ir,StudioSource::compile(ir,std::move(document)));}
        catch(const std::exception& e){
            if(std::string_view(e.what()).find(message)==std::string_view::npos)throw;
            ++failed;
            ensure(s.activeWorld==world&&s.epoch==epoch&&s.eval.graph.compute==installed,
                   "A rejected candidate changed the running scene");
            return;
        }
        throw std::runtime_error("Accepted invalid palette "+std::string(message));
    };
    reject([](Json& j){j["palette"]["actors"][0]["actor"]="traveller";},"match actor");
    reject([](Json& j){j["palette"]["actors"][1]["joints"]=82;},"match actor");
    reject([](Json& j){j["palette"]["actors"][1]["anchors"][0]["name"]="MissingBone";},"identity");
    reject([](Json& j){j["palette"]["actors"][0]["anchors"][1]["pivot"][0]=17;},"pivot");
    reject([](Json& j){j["palette"]["source"]["bytes"]=64;},"palette range");
    reject([](Json& j){j["steps"].back()["grid"]["count"]=1;},"palette writer");
    reject([](Json& j){auto k=j["steps"].back();k["name"]="second";j["steps"].push_back(k);},"palette writer");
    reject([](Json& j){j["buffers"].back()["life"]="persistent";},"skin matrices");
    reject([](Json& j){j["buffers"].back()["length"]=8;},"palette range");
    reject([](Json& j){j["steps"][1]["ports"][0]["publication"]["stride"]=16;},"record stride");
    reject([](Json& j){j["steps"][1]["ports"][0]["publication"]["format"]="other.v1";},"record format");
    render(2);

    // Replace the plan while all slots are live, then change it before
    // retiring each subsequent slot. Old frames can span three generations.
    auto sourcePlan=StudioSource::exportDocument(s.program);
    auto direct=sourcePlan;
    direct.erase("compute");
    auto edit=[&](Json doc){
        auto next=StudioSource::compile(ir,std::move(doc));
        auto seq=Sequence::read(next);
        auto pending=entities::Candidate::build(ir,next,s.imports(),{},&seq);
        auto flag=s.edit(next,pending.get());
        ensure(flag.compute&&!flag.sampling&&!flag.outputs&&!flag.constants,"Wrong compute edit class");
    };
    renderer.setTimingSink([&](const RenderTiming& t){retired.push_back(t);});
    keepPending=true;
    for(uint32_t i=0;i<Frames;++i)render(3+i);
    ensure(retired.empty(),"Did not fill frame slots");
    auto invalid=sourcePlan;
    invalid["compute"]["steps"][1]["ports"][0]["publication"]["format"]="other.v1";
    const auto serial=d.latest();
    bool refused=false;
    try{edit(std::move(invalid));}
    catch(const std::exception& e){
        if(std::string_view(e.what()).find("record format")==std::string_view::npos)throw;
        refused=true;
    }
    ensure(refused&&retired.empty()&&d.latest()==serial&&s.eval.graph.compute==installed,
           "A staged failure changed or drained the active computation");
    constexpr uint32_t swaps=2*Frames;
    for(uint32_t i=0;i<swaps;++i){
        const auto step=s.shown.tick;
        const bool on=i%2!=0;
        edit(on?sourcePlan:direct);
        ensure(retired.size()==i&&d.latest()==serial+i&&s.activeWorld==world&&s.epoch==epoch&&
               s.shown.tick==step&&bool(s.eval.graph.compute)==on&&renderer.requestedInputs().size()==size_t(on),
               "Structural edit changed the timeline or left an unbound input");
        render(3+Frames+i);
    }
    renderer.flush();
    renderer.setTimingSink({});
    keepPending=false;
    ensure(retired.size()==Frames+swaps,"Incomplete frame retirement");
    for(size_t i=0;i<retired.size();++i){
        const bool computed=i<Frames||((i-Frames)%2);
        const auto& frame=retired[i];
        ensure(frame.views==2&&!frame.readbackBytes&&frame.frame==3+i&&
               (computed?frame.userCompute>=0:frame.userCompute==0),"Wrong plan at retirement");
    }
    std::cout<<"live_swaps="<<swaps<<" live_readers="<<Frames<<" rejected=1 epoch="<<s.epoch<<'\n';
    // Reuse the existing frozen-camera fixture. Only the camera lens is
    // single-sampled. The animated stereo pipeline keeps its authored MSAA.
    auto scene=StudioSource::exportDocument(s.program);
    scene.erase("views");
    scene["outputs"]=StudioSource::exportDocument(Program::read(camera)).at("outputs");
    auto& targets=scene["outputs"]["targets"];
    ensure(targets.size()==2&&targets[1]["name"]=="record","Expected a record output");
    scene["outputs"]["pipelines"][1]["samples"]=1;
    s.open(ir,StudioSource::compile(ir,scene));
    ensure(s.epoch==epoch+1&&s.activeWorld!=world,"No distinct replacement world");
    renderer.snapshotBudget(1,256u*1024*1024);
    FreezeCamera frozen{1};
    render(0);render(1,&frozen,&immediate);
    ensure(frozen.result&&renderer.snapshot(frozen.result)->phase==FrozenPhase::Ready,
           "No frozen palette geometry");
    for(unsigned i=2;i<2+Frames;++i)render(i);
    scene.erase("compute");
    s.open(ir,StudioSource::compile(ir,scene));
    render(0);render(1,nullptr,&ordinary,{frozen.result,&delayed});
    constexpr size_t bytes=320*180*8;
    ensure(immediate.bytes==bytes&&delayed.bytes==bytes&&ordinary.bytes==bytes,"Invalid frozen extent");
    immediate.invalidate();delayed.invalidate();ordinary.invalidate();
    ensure(!std::memcmp(immediate.mapped,delayed.mapped,bytes)&&std::memcmp(immediate.mapped,ordinary.mapped,bytes)
           &&!renderer.snapshot(frozen.result)&&!renderer.snapshotBudget().reserved,
           "Frozen camera lost the original computed pose");
    std::cout<<"frozen_bytes="<<bytes<<" released=1\n";
    std::cout<<"candidate_rejected="<<failed<<" resumed=1 generation="<<s.epoch<<'\n';
}
}
int main(int argc,char** argv)try{
    if(argc==2&&std::string_view(argv[1])=="--describe"){describe();return 0;}
    Device d;
    d.init({},true,UINT32_MAX,14);
    if(argc==2&&std::string_view(argv[1])=="--share"){
        if(!interop::SharedBuffer::supported(d)){d.destroy();return 77;}
        share(d);
    }else{
        ensure(argc==6,"Expected bin, program, module, axis convention, camera fixture");
        check(d,argv[1],argv[2],argv[3],std::string_view(argv[4])=="mirror",argv[5]);
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Vulkan diagnostics during joint test");
    return 0;
}catch(const std::exception& e){
    std::cerr<<"Retarget: "<<e.what()<<'\n';
    return 1;
}
