#include "runtime/Startup.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <nlohmann/json.hpp>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace studio;
using Json=nlohmann::json;
namespace {
void check(bool ok){ if(!ok)throw std::runtime_error("Unexpected startup result"); }
template<class F>void reject(F f){
    try{ f(); }
    catch(const std::invalid_argument&){return;}
    throw std::runtime_error("Invalid startup was accepted");
}
}
int main()try{
    auto from=[](const Json& j){
        auto value=j.get<wire::RuntimePlan>();
        startup::validate(value);
        return value;
    };
    const auto legacy=startup::resolve(nullptr,{});
    check(!legacy.preset&&legacy.clock.fps==90&&legacy.clock.rate==120&&legacy.clock.seek==0);
    using Mode=wire::SimulationMode;
    using From=startup::Origin;
    check(legacy.simulation==Mode::Auto&&legacy.simulationSource==From::Default);
    const auto settings=Json::parse(R"({
      "base":{"simulation":"realtime"},
      "presets":[{"name":"inherit","settings":{}},
                 {"name":"automatic","settings":{"simulation":"auto"}},
                 {"name":"offline","settings":{"simulation":"fixed"}}],
      "defaultPreset":"inherit"
    })");
    const auto modes=from(settings);
    auto select=[&](const char* name){
        startup::Overrides args;
        args.preset=name;
        return startup::resolve(&modes,args);
    };
    check(startup::resolve(&modes,{}).simulation==Mode::Realtime);
    check(select("inherit").simulationSource==From::Program);
    check(select("automatic").simulation==Mode::Auto&&select("automatic").simulationSource==From::Preset);
    check(select("offline").simulation==Mode::Fixed);
    auto invalid=settings;
    invalid["presets"][0]["settings"]["simulation"]="unknown";
    reject([&]{from(invalid);});
    const auto doc=Json::parse(R"({
      "base":{"clock":{"physicsHz":120,"startSeconds":0.5}},
      "presets":[{"name":"a","settings":{"clock":{"displayHz":30,"physicsHz":60}}},
                 {"name":"b","settings":{"clock":{"startSeconds":0}}}],
      "defaultPreset":"a"
    })");
    const auto plan=from(doc);
    auto a=startup::resolve(&plan,{});
    check(a.preset=="a"&&a.clock.fps==30&&a.clock.rate==60&&a.clock.seek==.5);
    startup::Overrides args;
    args.preset="b";
    const auto b=startup::resolve(&plan,args);
    check(b.preset=="b"&&b.clock.fps==90&&b.clock.rate==120&&b.clock.seek==0);
    auto set=[&](std::string_view key,double n,double minimum,double maximum){
        return args.parseClock(key,[&](double lo,double hi){
            check(lo==minimum&&hi==maximum);
            return n;
        });
    };
    check(!set("--other",0,0,0));
    check(set("--fps",144,1,480)&&set("--rate",30,30,480)&&set("--time",0,0,3600));
    auto explicitClocks=startup::resolve(&plan,args);
    check(explicitClocks.clock.fps==144&&explicitClocks.clock.rate==30&&explicitClocks.clock.seek==0);
    std::ostringstream log;
    b.describe(log);
    check(log.str().contains("startSeconds_source=preset")&&log.str().contains("displayHz_source=default")
        &&log.str().contains("physicsHz_source=program"));
    args.preset="absent";
    reject([&]{startup::resolve(&plan,args);});
    reject([&]{startup::resolve(nullptr,args);});
    auto bad=doc;
    bad["presets"][1]["name"]="a";
    reject([&]{from(bad);});
    bad=doc;
    bad["defaultPreset"]="c";
    reject([&]{from(bad);});
    bad=doc;
    bad["presets"][1]["settings"]["clock"]["physicsHz"]=29;
    reject([&]{from(bad);});
    check(startup::resolve(&plan,{}).clock==a.clock);
    std::cout<<"Clock defaults, presets, sparse overrides and provenance passed\n";
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';return 1;
}
