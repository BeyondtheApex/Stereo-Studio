#include "physics/RecordingArchive.hpp"
#include "physics/SimulationStream.hpp"
#include "RecordedTrace.hpp"
#include <windows.h>
#include <array>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace studio;
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
template<class F> void reject(F&& f){
    try{f();}catch(const std::invalid_argument&){return;}
    throw std::runtime_error("Invalid recording accepted");
}
void run(){
    PhysicsConfig config;
    config.backend=PhysicsBackend::Cpu;
    std::array<BodyLoad,1> force{BodyLoad{propBody,{.25f,0,0}}};
    std::vector<PhysicsInput> commands(240);
    for(size_t i=0;i<commands.size();++i){
        auto& in=commands[i];
        in.target=tableTarget(config,i+1);
        in.effectiveTick=i+1;
        if(i==1)in.loads=force;
    }
    std::vector<PhysicsState> states;
#if defined(STUDIO_SOLVER_NONE)
    // The SDK-free build consumes explicit test data. Live-mode runs below
    // independently require PhysX output for all 240 requests.
    for(size_t i=0;i<=commands.size();++i){
        auto& s=states.emplace_back();
        s.tick=i;
        s.generation=6;
        s.hand.position=i?commands[i-1].target:config.handStart;
        s.contacts.valid=true;
        s.contacts.entered=i==70;
        s.contacts.exited=i==170;
    }
#else
    {
        Physics live({},config);
        states.push_back(live.state());
        for(const auto& command:commands)states.push_back(live.step(command));
        check(live.metrics().steps==commands.size(),"A captured live command was rejected");
    }
#endif
    check(!GetModuleHandleW(L"studio_physx.dll"),"Live module is still in use");
    reject([&]{(void)recordedSolver(config,commands,std::span(states).subspan(1));});
    auto broken=states;
    broken[3].tick=9;
    reject([&]{(void)recordedSolver(config,commands,broken);});
    broken[3]=states[3];
    ++broken[3].topology;
    reject([&]{(void)recordedSolver(config,commands,broken);});
    broken[3]=states[3];
    broken[3].gpu.bytes=112;
    reject([&]{(void)recordedSolver(config,commands,broken);});

    broken[3]=states[3];
    broken[3].hand.position.y=std::numeric_limits<float>::quiet_NaN();
    reject([&]{(void)recordedSolver(config,commands,broken);});

    auto encoded=encodeRecording(config,commands,states);
    reject([&]{decodeRecording(std::span(encoded).subspan(1));});
    encoded.back()^=std::byte{1};
    reject([&]{decodeRecording(encoded);});
    reject([&]{encodeRecording(config,commands,broken);});
    encoded.back()^=std::byte{1};
    auto archived=decodeRecording(encoded);
    check(archived.config.fixedDt==config.fixedDt&&archived.steps==commands.size(),"Wrong recorded scene");
    SimulationStream fromFile(archived.provider,{},archived.config);
    PhysicsProvider recorded(recordedSolver(config,commands,states));
    auto sdk=recorded.acquire({});
    auto wrong=config;
    wrong.fixedDt*=2;
    reject([&]{Physics mismatch(sdk,{},wrong);});
    SimulationStream stream(sdk,{},config);
    SimulationStream second(sdk,{},config);
    uint64_t entered{},exited{};
    for(size_t i=0;i<commands.size();++i){
        PhysicsReceipt receipt{};
        auto input=commands[i];
        input.receipt=&receipt;
        if(i==1){
            force[0].force.x=12;
            check(stream.step(input).status==PhysicsCommitStatus::Rejected&&!receipt.appliedNs,
                  "Recording borrowed the caller's input memory");
            force[0].force.x=.25f;
        }
        if(i==50){
            auto changed=input;
            changed.grip=!changed.grip;
            check(stream.step(changed).status==PhysicsCommitStatus::Rejected&&!receipt.appliedNs,
                  "Changed recording input silently consumed the next sample");
        }
        const auto saved=fromFile.step(input);
        const auto actual=stream.step(input);
        check(saved.status==PhysicsCommitStatus::Published&&saved.state.tick==actual.state.tick&&
              saved.state.hand.position==actual.state.hand.position&&
              saved.state.prop.linearVelocity==actual.state.prop.linearVelocity&&
              saved.state.contacts.handImpulse==actual.state.contacts.handImpulse&&
              saved.state.contacts.handTableImpulse==actual.state.contacts.handTableImpulse,
              "Archived input rows or state diverged");
        const auto& expected=states[i+1];
        auto& s=actual.state;
        check(actual.status==PhysicsCommitStatus::Published&&s.generation==expected.generation&&
              s.tick==expected.tick&&s.topology==expected.topology&&s.hand.position==expected.hand.position&&
              s.prop.position==expected.prop.position&&s.prop.rotation==expected.prop.rotation&&
              s.contacts.handTableImpulse==expected.contacts.handTableImpulse&&
              s.contacts.entered==expected.contacts.entered&&s.contacts.exited==expected.contacts.exited&&
              receipt.appliedTick==s.tick&&receipt.feedbackTick==s.tick&&!s.gpu.buffer,
              "Solver playback diverged from the recorded stream");
        entered+=s.contacts.entered;
        exited+=s.contacts.exited;
        check(!stream.latest()->state.contacts.entered&&!stream.latest()->state.contacts.exited,
              "A retained pose repeated an input event");
    }
    check(second.latest()->state.tick==0&&entered==1&&exited==1,"Recording cursor shared state or lost contact edges");
    check(stream.step({.target=config.handStart}).status==PhysicsCommitStatus::Rejected,
          "Playback wrapped without a requested loop");
    auto stats=stream.solver().metrics();
    check(stats.steps==240&&stats.rejectedCommands==3&&!stats.sdkSubmissions&&!stats.bodyReadbacks&&
          !stream.solver().storage(false),"Recorded provider ran a live solver");
    stream.prepareLoop();
    check(stream.rewindLoop()==PhysicsCommitStatus::Published,"Playback rewind failed");
    auto stale=commands.front();
    stale.generation=states.front().generation;
    check(stream.step(stale).status==PhysicsCommitStatus::Rejected,"Old-generation input advanced the loop");
    check(stream.latest()->state.generation!=states.front().generation&&
          stream.step(commands.front()).status==PhysicsCommitStatus::Published,"Playback did not renew its generation");
    stream.finishLoop();
    check(!GetModuleHandleW(L"studio_physx.dll"),"Playback reloaded the live module");
#if defined(STUDIO_SOLVER_NONE)
    check(!GetModuleHandleW(L"PhysX_64.dll"),"SDK-free recording acquired the live SDK");
#endif
    std::printf("recording ticks=%llu rejected=%llu entered=%llu exited=%llu sdkSubmissions=%llu\n",
                stats.steps,stats.rejectedCommands,entered,exited,stats.sdkSubmissions);
}
}
int main()try{
    run();
    return 0;
}catch(const std::exception& error){
    std::fprintf(stderr,"%s\n",error.what());
    return 1;
}
