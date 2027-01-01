#include "physics/SimulationStream.hpp"
#include "RecordedTrace.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

extern "C" int exerciseSolver(StudioSolverQuery);
#if defined(STUDIO_SOLVER_BUILTIN)
extern "C" const StudioSolver* studio_solver_v1(uint32_t,uint32_t)noexcept;
#endif
extern "C" const StudioSolver* invalidSolver(uint32_t,uint32_t);
extern "C" const StudioSolver* oldInputSolver(uint32_t,uint32_t);
extern "C" const StudioSolver* incompleteSolver(uint32_t,uint32_t);

namespace {
using namespace studio;
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
template<class F> void reject(F&& f,std::string_view message){
    try{f();}
    catch(const std::exception& e){
        if(std::string_view(e.what()).contains(message))return;
        throw;
    }
    throw std::runtime_error("Provider accepted an invalid request");
}
bool loaded(){return GetModuleHandleW(L"studio_physx.dll")!=nullptr;}
bool vendor(){
    return GetModuleHandleW(L"PhysX_64.dll")||GetModuleHandleW(L"PhysXFoundation_64.dll")||
           GetModuleHandleW(L"PhysXCommon_64.dll")||GetModuleHandleW(L"PhysXCooking_64.dll");
}
void bindings(){
    reject([]{PhysicsSdk rejected{StudioSolverQuery{}};},"Incompatible");
    reject([]{PhysicsSdk rejected(invalidSolver);},"Incompatible");
    reject([]{PhysicsSdk rejected(oldInputSolver);},"Incompatible");
    reject([]{PhysicsSdk rejected(incompleteSolver);},"Incomplete");
    check(!loaded()&&!vendor(),"ABI admission loaded a solver before a world requested it");
}

// No Vulkan instance, window, camera, buffer pool or publication is required
// to deliver real CPU contacts to a logic consumer.
void logic(const PhysicsSdk& sdk,PhysicsConfig cfg){
    Physics solver(sdk,{},cfg);
    auto gen=solver.state().generation;
    PhysicsInput input;
    input.target=cfg.handStart;
    input.generation=gen;
    input.effectiveTick=2;
    check(!solver.step(input).tick,"Accepted a future command");
    input.effectiveTick=1;
    input.generation=gen+1;
    check(!solver.step(input).tick,"Accepted a stale command");
    input.generation=gen;
    uint32_t entered=0,exited=0;
    for(uint64_t tick=1;tick<=240;++tick){
        input.effectiveTick=tick;
        input.target=tableTarget(cfg,tick);
        const auto state=solver.step(input);
        check(state.tick==tick&&state.generation==gen,"Incorrect input clock");
        check(!state.gpu.buffer&&!state.dynamics.pad.buffer&&!state.dynamics.fluid.buffer,
              "A logic-only world published GPU buffers");
        check(state.contacts.valid,"Invalid CPU contacts");
        entered+=state.contacts.entered;
        exited+=state.contacts.exited;
        if(tick==135)check(state.contacts.handTable&&state.hand.position.y>=cfg.tableTop+cfg.handRadius-.004f,
                           "No contact response in logic-only scene");
    }
    const auto stats=solver.metrics();
    check(entered==1&&exited==1,"Contact edge missing or repeated");
    check(stats.steps==240&&stats.rejectedCommands==2&&stats.inputBatches==242&&
          !stats.inputRows&&!stats.inputBytes&&!stats.sdkSubmissions&&!stats.errors&&!stats.warnings,
          "Unexpected logic-only traffic");
    std::cout<<"logic steps="<<stats.steps<<" entered="<<entered<<" exited="<<exited
             <<" rejected="<<stats.rejectedCommands<<" gpu_submissions="<<stats.sdkSubmissions<<'\n';
}
void readers(PhysicsProvider& source,PhysicsConfig cfg){
    PhysicsRead left,right;
    {
        SimulationStream stream(source.acquire({}),{},cfg,{.singleReaders=2});
        const auto original=stream.latest();
        PhysicsInput command;
        command.target=cfg.handStart;
        command.generation=original->state.generation;
        command.effectiveTick=1;
        constexpr BodyLoad load{propBody,{.001f,0,0},{}};
        command.loads={&load,1};
        auto result=stream.step(command);
        check(result.status==PhysicsCommitStatus::Published&&result.state.tick==1,"Failed to publish");
        left=stream.latest();
        right=stream.latest();
        check(left&&right&&left->sequence==right->sequence&&left->world==right->world,"Independent readers diverged");
        check(stream.publish().status==PhysicsCommitStatus::Reused,"Repeated reader advanced solver");
        const auto stats=stream.solver().metrics();
        check(stats.steps==1&&stats.inputBatches==1&&stats.inputRows==1&&stats.inputBytes==sizeof(BodyLoad),
              "Work multiplied by the number of readers");
        check(stream.stats().pinned==2,"The second consumer pinned a duplicate slot");
    }
    check(vendor()&&left->state.tick==1,"World retirement released a live publication");
    {
        // A second registration while the old reader survives must share
        // the original foundation and obtain a new world identifier.
        SimulationStream next(source.acquire({}),{},cfg);
        check(next.latest()->world!=right->world,"Replacement reused the retired world identity");
    }
    left.reset();
    check(vendor()&&right->state.tick==1,"First release dropped the final reader");
    right.reset();
    check(!loaded(),"Provider still resident after its last world and reader");
#if defined(STUDIO_SOLVER_MODULE)
    std::cout<<"resident_after_retirement main="<<bool(GetModuleHandleW(L"PhysX_64.dll"))
             <<" cooking="<<bool(GetModuleHandleW(L"PhysXCooking_64.dll"))
             <<" common="<<bool(GetModuleHandleW(L"PhysXCommon_64.dll"))
             <<" foundation="<<bool(GetModuleHandleW(L"PhysXFoundation_64.dll"))<<'\n';
    check(vendor(),"The process SDK code owner was prematurely released");
#endif
}
}

int main(int argc,char** argv)try{
    check(!vendor()&&!loaded(),"The build loaded physics at process startup");
    PhysicsProvider source;
    bindings();
#if defined(STUDIO_SOLVER_NONE)
    reject([&]{source.acquire({});},"excludes the solver provider");
    check(!loaded()&&!vendor(),"Excluded solver used a fallback");
    std::cout<<"PASS solver excluded\n";
#else
    if(argc==2&&std::string_view(argv[1])=="--missing"){
        reject([&]{source.acquire({});},"Cannot load solver provider");
        check(!loaded()&&!vendor(),"Failed registration retained a library");
        std::cout<<"PASS missing provider refused\n";
        return 0;
    }
    PhysicsConfig settings;
    settings.backend=PhysicsBackend::Cpu;
    {
        auto sdk=source.acquire({});
#if defined(STUDIO_SOLVER_MODULE)
        check(loaded(),"The expected DLL provider was not registered");
#else
        check(!loaded(),"Builtin registration loaded a second solver");
#endif
        logic(sdk,settings);
    }
    check(!loaded(),"Logic-only world retained the provider");
    readers(source,settings);
#if defined(STUDIO_SOLVER_MODULE)
    auto module=LoadLibraryExW(L"studio_physx.dll",nullptr,LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
    check(module!=nullptr,"The independently loaded provider is missing");
    const auto query=std::bit_cast<StudioSolverQuery>(GetProcAddress(module,"studio_solver_v1"));
    const int verified=exerciseSolver(query);
    FreeLibrary(module);
    check(verified&&!loaded(),"The C consumer failed to use the standalone provider");
#else
    check(exerciseSolver(studio_solver_v1),"The C consumer failed to use the builtin provider");
#endif
    std::cout<<"PASS solver lifetime readers=2 publications=1\n";
#endif
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
