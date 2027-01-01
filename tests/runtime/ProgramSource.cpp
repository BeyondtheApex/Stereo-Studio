#include "runtime/StudioSource.hpp"
#include "runtime/Program.hpp"
#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace studio;

namespace {
void check(bool value) {
    if(!value)throw std::runtime_error("Unexpected program source state");
}
template<class F> void invalid(F&& operation) {
    try { operation(); }
    catch(const std::exception&) { return; }
    throw std::runtime_error("Accepted invalid program source");
}
}

int main(int argc,char** argv) try {
    check(argc==2);
    std::ifstream stream(argv[1],std::ios::binary);
    std::string source(std::istreambuf_iterator<char>{stream},{});
    check(!source.empty());
    const auto program=Program::read(argv[1]);
    auto memory=Program::decode("not-an-actual-folder/memory.json",source);
    check(program.sameSource(memory)&&program.sameStage(memory)&&program.sameRuntime(memory)&&program.summary()==memory.summary());
    // A fresh admission can name only the exact file revision it consumed.
    // Reusing that revision does not bless a different path, damaged source
    // or a later declaration with a matching size and timestamp.
    Program::Snapshot expired;
    bool reused=false;
    {
        check(core::Document::read(argv[1]).originalBytes().empty());
        auto observed=core::Document::read(argv[1],Program::maxSourceBytes,true);
        check(observed.originalBytes()==source);
        auto watched=Program::read(std::move(observed));
        expired=watched.snapshot();
        auto copy=Program::reload(argv[1],source,expired,reused);
        check(reused&&watched.sameSource(copy)&&program.sameSource(copy));
        Program::reload("elsewhere/scene.json",source,expired,reused);
        check(!reused);
        auto spaced=Program::reload(argv[1]," "+source,expired,reused);
        check(!reused);
        const auto reordered=Program::reload(argv[1],"\t"+source,spaced.snapshot(),reused);
        check(!reused&&reordered.sameSource(watched));
        Program::reload(argv[1],source,memory.snapshot(),reused);
        check(!reused);
        auto changed=source;
        changed.at(changed.find("duration"))='q';
        auto error=[&](bool cached){
            try{
                if(cached)Program::reload(argv[1],changed,expired,reused);
                else Program::decode(argv[1],changed);
            }catch(const std::exception& e){return std::string(e.what());}
            return std::string{};
        };
        const auto plain=error(false);
        check(!plain.empty()&&plain==error(true)&&!reused);
        changed=source;
        changed.at(changed.find("\"duration\""))=':';
        const auto syntax=error(false);
        check(!syntax.empty()&&syntax==error(true)&&!reused);
        Program::reload(argv[1],source,expired,reused);
        check(reused);
    }
    Program::reload(argv[1],source,expired,reused);
    check(!reused);
    check(program.trackCount()==memory.trackCount()&&program.keyCount()==memory.keyCount());
    source.assign(source.size(),' ');
    Evaluation a,b;
    program.init(a);memory.init(b);
    for(unsigned i=0;i<45;++i) {
        const auto t=program.duration()*i/44;
        program.evaluate(t,a);memory.evaluate(t,b);
        check(a.scene.camera.pivot==b.scene.camera.pivot&&a.scene.target==b.scene.target&&
              a.scene.grip==b.scene.grip&&a.pose.feet==b.pose.feet);
    }
    // Exports are detached. Render-only sections may change without replacing
    // the actors, their runtime configuration or any simulation state.
    auto snapshot=StudioSource::exportDocument(program);
    auto changed=snapshot;
    changed["contract"]={{"major",1},{"minor",0}};
    auto features=StudioSource::compile(argv[1],changed);
    check(!features.sameSource(program)&&features.sameRuntime(program)&&program.sameRuntime(features));
    check(features.sameStage(program)&&!features.hasPresentation()&&features.hasReactions()==program.hasReactions());
    check(snapshot==StudioSource::exportDocument(program));
    changed["history"]=0.5;
    auto edited=StudioSource::compile(argv[1],changed);
    check(!edited.sameRuntime(program)&&!program.sameRuntime(edited)&&edited.sameStage(program));
    auto stages=snapshot;
    stages.erase("world");
    auto bare=StudioSource::compile(argv[1],stages);
    check(!bare.sameRuntime(program)&&!program.sameRuntime(bare)&&!bare.sameStage(program)&&!program.sameStage(bare));
    stages["on"]=nlohmann::json::array();
    check(!StudioSource::compile(argv[1],stages).hasReactions());
    for(const auto* feature:{"startup","presentation"}){
        auto next=snapshot;
        next["contract"]={{"major",1},{"minor",0},{feature,1}};
        invalid([&]{StudioSource::compile(argv[1],next);});
    }
    changed["shadowInput"]=true;
    invalid([&]{StudioSource::compile(argv[1],changed);});
    check(program.sameSource(memory)&&StudioSource::exportDocument(program)==snapshot);
    invalid([] {Program::decode("","");});
    invalid([&] {Program::decode("",StudioSource::exportDocument(program).dump()+" {}");});
    invalid([&] {Program::decode("",StudioSource::exportDocument(program).dump()+std::string(Program::maxSourceBytes,' '));});
    invalid([&] {Program::decode("",StudioSource::exportDocument(program).dump().substr(0,45));});
    invalid([] {Program::read("not-an-actual-folder/missing.json");});
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
