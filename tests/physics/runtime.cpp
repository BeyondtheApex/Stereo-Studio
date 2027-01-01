// Real fixed-step ECS consumer with no renderer or GPU device. Only the host
// selects live, external or recorded solvers. Receipts must agree across all three.
#include "physics/RecordingArchive.hpp"
#include "core/Digest.hpp"
#include "runtime/solver/SolverStep.hpp"
#include "RecordedTrace.hpp"
#include <windows.h>
#include <array>
#include <string>
#include <cstdio>
#include <fstream>
#include <cstring>
#include <vector>

namespace {
using namespace studio;
constexpr uint64_t steps=240;
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
bool loaded(const wchar_t* name){return GetModuleHandleW(name)!=nullptr;}
void noDisplay(){
    for(auto name:{L"SDL3.dll",L"openxr_loader.dll",L"studio_renderer.dll"})
        check(!loaded(name),"Unexpected presentation dependency in the logic host");
}
void noSolver(){
    for(auto name:{L"studio_physx.dll",L"PhysX_64.dll",L"PhysXCommon_64.dll",
                   L"PhysXCooking_64.dll",L"PhysXFoundation_64.dll"})
        check(!loaded(name),"Disabled solver or graphics library was loaded");
#if !defined(STUDIO_SOLVER_BUILTIN)
    check(!loaded(L"vulkan-1.dll"),"Unexpected graphics loader in the headless client");
#endif
    noDisplay();
}

struct Target {
    uint64_t tick;
    glm::vec3 position;
    uint32_t grip;
};
struct Sample {
    uint64_t tick,generation,topology;
    glm::vec3 hand,prop;
    float impulse;
    uint32_t valid,entered,exited;
    bool operator==(const Sample&)const=default;
};
static_assert(sizeof(Target)==24&&sizeof(Sample)==64);
template<class T>
T read(runtime::Host& host,runtime::Column column,entities::Handle owner){
    const auto data=host.records(column).data;
    const auto owners=host.owners(column);
    check(data.size()==sizeof(T)&&owners.size()==1&&owners[0]==owner,"Unrelated ECS sample");
    T actual;
    std::memcpy(&actual,data.data(),sizeof(T));
    return actual;
}
wire::RuntimeIR plan(){
    wire::RuntimeIR ir;
    ir.fixedHz=120;
    ir.entities.push_back({"control","hand"});
    ir.columns.emplace();
    ir.columns->push_back({"command","target.v1",sizeof(Target),1});
    ir.columns->push_back({"observed","motion.v1",sizeof(Sample),1});
    return ir;
}
struct Tape {
    PhysicsConfig config;
    std::vector<PhysicsInput> commands;
    std::vector<PhysicsState> states;
    bool loaderDuring{};
    Tape(){
        config.backend=PhysicsBackend::Cpu;
        for(uint64_t tick=1;tick<=steps;++tick)
            commands.push_back({.target=tableTarget(config,tick),.effectiveTick=tick});
    }
    void fixture(){
        for(uint64_t tick=0;tick<=steps;++tick){
            auto& row=states.emplace_back();
            row.tick=tick;
            row.generation=3;
            row.hand.position=tick?commands[tick-1].target:config.handStart;
            row.prop.position=config.propStart;
            row.contacts.valid=true;
            row.contacts.entered=tick==70;
            row.contacts.exited=tick==170;
        }
    }
};

struct Program {
    std::filesystem::path ir,module;
    explicit operator bool()const{return !ir.empty();}
};
template<class F> void reject(F f,std::string_view reason){
    try{f();}
    catch(const std::exception& e){
        if(std::string_view(e.what()).contains(reason))return;
        throw;
    }
    throw std::runtime_error("An invalid solver operation was accepted");
}
std::vector<Sample> exercise(Tape& tape,PhysicsProvider& provider,bool live,bool external,const Program& program){
    runtime::Host host;
    const auto ir=plan();
    const std::array modules{runtime::Module{"observe",program.module}};
    if(program)host.load(program.ir,modules,!live);
    else host.install(ir,{},!live);
    const auto owner=host.entity("control","hand");
    const auto command=host.column("command","target.v1",sizeof(Target),1);
    const auto observed=host.column("observed","motion.v1",sizeof(Sample),1);
    runtime::SolverBinding binding{owner,"command","observed",program?"solver.feedback":""};
    auto disabled=PhysicsProvider::disabled();
    reject([&]{runtime::SolverStep port(host,binding,disabled,tape.config);},"disabled");
    auto wrong=tape.config;wrong.fixedDt*=2;
    reject([&]{runtime::SolverStep port(host,binding,provider,wrong);},"fixed rate");
    wrong=tape.config;wrong.backend=PhysicsBackend::VulkanDirect;
    reject([&]{runtime::SolverStep port(host,binding,provider,wrong);},"CPU solver");
    auto bad=binding;bad.command="observed";
    reject([&]{runtime::SolverStep port(host,bad,provider,tape.config);},"Column schema");
    check(host.version().sequence==0&&!loaded(L"studio_physx.dll"),"Invalid binding activated the provider");
    if(program){
        auto key=host.input("solver.feedback","motion.v1",sizeof(Sample));
        check(!host.pending(key),"Spurious pending feedback");
        reject([&]{runtime::SolverStep::control(host,"trajectory",steps,0,{},1);},"row or owner");
        auto first=host.entity("take","1");
        reject([&]{runtime::SolverStep::control(host,"trajectory",steps,0,first,UINT64_MAX);},"Invalid Runtime solver target");
    }
    std::vector<Sample> rows;
    rows.reserve(steps);
    uint32_t entered{},exited{};
    PhysicsRead held;
    {
        runtime::SolverStep port(host,binding,provider,tape.config,{.singleReaders=0});
        auto pressure=port.latest();
        if(live){
            tape.loaderDuring=loaded(L"vulkan-1.dll");
            tape.states.push_back(port.solver().state());
        }
        for(uint64_t tick=1;tick<=steps;++tick){
            auto input=tape.commands[tick-1];
            if(program){
                const auto source=host.entity("take",std::to_string(tick));
                auto authored=runtime::SolverStep::control(host,"trajectory",steps,uint32_t(tick-1),source,tick);
                check(authored.target==input.target&&authored.grip==input.grip,"Authored control differs from the reference");
                input=authored;
            }
            PhysicsReceipt receipt{};
            input.receipt=&receipt;
            auto unchanged=[&](entities::Handle actor,PhysicsInput attempt,PhysicsCommitStatus expected){
                const auto prior=host.records(observed).version;
                const auto accepted=host.records(command).version;
                const auto clock=host.version();
                const auto result=port.advance(actor,attempt);
                check(result.physics.status==expected&&!receipt.appliedTick&&!result.runtime.version.sequence&&
                      port.latest()->state.tick==tick-1&&host.records(observed).version==prior&&
                      host.records(command).version==accepted&&host.version()==clock,"Discarded control changed state");
            };
            if(tick==2){
                unchanged(owner,input,PhysicsCommitStatus::ReaderPressure);
                pressure.reset();
            }
            if(tick==50){
                const auto rejected=PhysicsCommitStatus::Rejected;
                auto future=input;++future.effectiveTick;
                unchanged(owner,future,rejected);
                auto old=input;--old.effectiveTick;
                unchanged(owner,old,rejected);
                auto stale=input;stale.generation=port.latest()->state.generation+1;
                unchanged(owner,stale,rejected);
                auto topology=input;topology.topology=port.latest()->state.topology+1;
                unchanged(owner,topology,rejected);
                auto missing=input;missing.effectiveTick=0;
                unchanged(owner,missing,rejected);
                auto device=input;device.output=PhysicsOutput::DeviceOnly;
                unchanged(owner,device,rejected);
                auto invalid=input;invalid.target.x=NAN;
                unchanged(owner,invalid,rejected);
                unchanged({},input,rejected);
                auto broken=ir;broken.fixedHz=0;
                reject([&]{host.install(broken);},"fixedHz");
            }
            const auto [result,step]=port.advance(owner,input);
            check(step.version.sequence==tick&&step.seconds==double(tick)/ir.fixedHz&&
                  host.seconds()==step.seconds,"Unexpected fixed clock");
            const auto accepted=read<Target>(host,command,owner);
            check(accepted.tick==tick&&accepted.position==input.target&&accepted.grip==uint32_t(input.grip),
                  "Unrelated control was accepted");
            const auto& s=result.state;
            check(result.status==PhysicsCommitStatus::Published&&s.tick==tick&&s.generation&&s.topology&&
                  receipt.appliedTick==tick&&receipt.feedbackTick==tick&&!s.gpu.buffer&&
                  !s.dynamics.pad.buffer&&!s.dynamics.fluid.buffer,"Invalid CPU publication");
            if(live)tape.states.push_back(s);
            const auto& c=s.contacts;
            rows.push_back(read<Sample>(host,observed,owner));
            check(rows.back()==Sample{s.tick,s.generation,s.topology,
                s.hand.position,s.prop.position,c.handTableImpulse,c.valid,c.entered,c.exited},"Lost motion sample");
            if(program){
                check(step.events.size()==1&&step.events[0]==1&&host.sources().size()==1&&
                      host.sources()[0].name=="solver.receipt","Missing feedback event");
                constexpr std::array selection{0u};
                const auto out=host.capture(step.version,selection).views.front();
                check(out.timestampNs==int64_t(tick*1'000'000'000/host.fixedHz())&&
                      out.data.size()==sizeof(Sample)&&std::memcmp(out.data.data(),&rows.back(),sizeof(Sample))==0,
                      "Native feedback receipt is stale");
            }else check(step.events.empty()&&host.sources().empty(),"Unrequested observer initialized");
            entered+=rows.back().entered;
            exited+=rows.back().exited;
            held=port.latest();
            check(held&&held->state.tick==tick&&!held->state.contacts.entered&&!held->state.contacts.exited,
                  "Retained read duplicated contact edges");
        }
        const auto costs=port.solver().metrics();
        check(costs.steps==steps&&!costs.sdkSubmissions&&!costs.bodyReadbacks,
              "An inactive device path received work");
        noDisplay();
        reject([&]{runtime::SolverStep late(host,binding,provider,tape.config);},"before the first");
        host.install(ir);
        reject([&]{port.advance(owner,{});},"Stale Runtime solver");
        check(!host.alive(owner)&&host.version().sequence==0&&held->state.tick==steps,
              "Replacing the host corrupted a solver lease or retained a stale owner");
    }
    check(entered==1&&exited==1,"Table contact boundaries missing or duplicated");
    if(external)check(loaded(L"studio_physx.dll"),"Live reader lost its provider");
    host.close();
    held.reset();
    check(!loaded(L"studio_physx.dll"),"Final read left the solver module installed");
    return rows;
}

std::vector<std::byte> readClip(const std::filesystem::path& name){
    std::ifstream in(name,std::ios::binary|std::ios::ate);
    const auto n=in.tellg();
    check(in&&n>0&&uint64_t(n)<=maxSolverRecordingBytes,"Invalid solver recording file");
    std::vector<std::byte> bytes(static_cast<size_t>(n));
    in.seekg(0);
    check(bool(in.read(reinterpret_cast<char*>(bytes.data()),bytes.size())),"Cannot read solver recording");
    return bytes;
}
void writeClip(const std::filesystem::path& name,const Tape& tape){
    const auto bytes=encodeRecording(tape.config,tape.commands,tape.states);
    std::ofstream out(name,std::ios::binary|std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
    out.close();
    check(bool(out),"Cannot write solver recording");
}

void invalidBindings(const Program& program){
    runtime::Host host;
    const std::array modules{runtime::Module{"observe",program.module}};
    host.load(program.ir,modules);
    const auto owner=host.entity("control","hand");
    runtime::SolverBinding binding{owner,"command","observed","solver.feedback"};
    PhysicsConfig config;
    config.backend=PhysicsBackend::Cpu;
    uint32_t resolutions{};
    PhysicsProvider trap([&]{++resolutions;return std::filesystem::path{};});
    auto command=host.column("command","target.v1",sizeof(Target),1);
    auto rival=host.create("control","rival");
    const Target value{};
    host.put(command,rival,std::as_bytes(std::span{&value,1}));
    reject([&]{runtime::SolverStep port(host,binding,trap,config);},"different owner");
    check(host.remove(command,rival)&&host.destroy(rival),"Failed to remove an occupied row");
    auto feedback=host.input("solver.feedback","motion.v1",sizeof(Sample));
    const Sample motion{};
    const StudioMark mark{owner,1};
    check(host.post(feedback,std::as_bytes(std::span{&motion,1}),std::span{&mark,1},1),
          "Failed to prepare a busy input");
    reject([&]{runtime::SolverStep port(host,binding,trap,config);},"occupied");
    check(host.pending(feedback)==1&&!resolutions,"Cold rejection resolved a solver or consumed input");
    host.install(plan());
    reject([&]{host.pending(feedback);},"Stale Runtime input");
    reject([&]{runtime::SolverStep port(host,{owner,"command","observed"},trap,config);},"Stale Runtime solver");
    check(!resolutions,"Stale actor resolved a solver");
}
void run(int argc,wchar_t** argv){
    Program program;
    if(argc>=4&&std::wstring_view(argv[1])==L"--program"){
        program={argv[2],argv[3]};
        argc-=3;argv+=3;
    }
    std::filesystem::path save,load;
    if(argc>=3&&std::wstring_view(argv[1])==L"--record"){
        save=argv[2];argc-=2;argv+=2;
    }else if(argc==3&&std::wstring_view(argv[1])==L"--replay"){
        load=argv[2];argc-=2;argv+=2;
    }
    const bool live=argc==2&&std::wstring_view(argv[1])==L"--live";
    const bool external=argc==3&&std::wstring_view(argv[1])==L"--module";
    check(argc==1||live||external,"Expected no arguments, --live, or --module <absolute DLL path>");
    noSolver();
    if(program)invalidBindings(program);
    Tape tape;
    std::vector<Sample> expected,replay;
    if(!load.empty()){
        auto scene=decodeRecording(readClip(load));
        check(scene.steps==steps,"Unexpected solver recording duration");
        tape.config=scene.config;
        PhysicsProvider recorded(std::move(scene.provider));
        replay=exercise(tape,recorded,false,false,program);
    }else{
        if(live||external){
            PhysicsProvider provider;
            if(external)provider=PhysicsProvider([&]{return std::filesystem::path(argv[2]);});
            expected=exercise(tape,provider,true,external,program);
        }else tape.fixture();
        if(!save.empty())writeClip(save,tape);
        PhysicsProvider recorded(recordedSolver(tape.config,tape.commands,tape.states));
        replay=exercise(tape,recorded,false,false,program);
    }
    check((expected.empty()||replay==expected)&&replay.size()==steps,"ECS replay diverged from live CPU motion");
    if(!live&&!external)noSolver();
    const auto digest=assets::hexDigest(std::as_bytes(std::span(replay)));
    std::printf("motion=%s\n",digest.c_str());
    std::printf("runtime_solver controls=240 feedback=%u pressure=1 stale=1 live=%d external=%d ticks=%llu edges=2 early_rejected=1 renderer=0 "
                "module_after=0 vulkan_during=%d vulkan_after=%d sdk_after=%d\n",program?240u:0u,live||external,external,steps,tape.loaderDuring,
                loaded(L"vulkan-1.dll"),loaded(L"PhysX_64.dll"));
}
}
int wmain(int argc,wchar_t** argv)try{
    run(argc,argv);
    return 0;
}catch(const std::exception& error){
    std::fprintf(stderr,"%s\n",error.what());
    return 1;
}
