// Built only against a variant with extra TypeSpec members. No second copy of
// the production runtime is linked to this process.
#include "runtime/Program.hpp"
#include "runtime/Startup.hpp"
#include "contracts/generated/Bindings.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <nlohmann/json.hpp>

using namespace studio;
int main() {
    // One declaration supplies the wire decoder, default, native field, range
    // and command-line mapping of a previously unknown clock.
    if(startup::resolve(nullptr,{}).clock.trialHz!=24)return 20;
    auto request=nlohmann::json::parse(R"({"base":{"clock":{"trialFrequency":42}}})");
    auto settings=request.get<wire::RuntimePlan>();
    startup::Overrides cli;
    if(startup::resolve(&settings,cli).clock.trialHz!=42)return 21;
    if(!cli.parseClock("--trial-hz",[](double lo,double hi){return lo==2&&hi==100?63:0;}))return 22;
    if(startup::resolve(&settings,cli).clock.trialHz!=63)return 23;
    request["base"]["clock"]["trialFrequency"]=101;
    try {
        (void)request.get<wire::RuntimePlan>();
        return 24;
    } catch(const std::invalid_argument&) {}
    // Read a previously accepted record without the new member. Distinguish
    // absence from explicit zero, and preserve each on re-encoding.
    auto source=nlohmann::json::parse(R"({
        "name":"preview","grouping":"auto","views":[{"name":"left","source":"scene"}],
        "outputs":[{"name":"preview","stage":"display"}]
    })");
    const auto original=source.get<wire::RenderPipeline>();
    if(original.trialBudget||nlohmann::json(original)!=source)return 10;
    source["trialBudget"]=0u;
    const auto zero=source.get<wire::RenderPipeline>();
    if(!zero.trialBudget||*zero.trialBudget!=0u||nlohmann::json(zero)!=source)return 11;
    if(original.sameExceptNodes(zero)||zero.sameExceptNodes(original))return 13;
    auto graph=original;
    graph.nodes.emplace().emplace_back();
    if(!graph.sameExceptNodes(original)||graph==original)return 14;
    source["trialBudget"]=-1;
    try {
        (void)source.get<wire::RenderPipeline>();
        return 12;
    } catch(const std::invalid_argument&) {}
    // Nested dictionary values obey the same generated bounds and paths.
    nlohmann::json stage={{"version",1},{"params",nlohmann::json::array()}};
    auto& entry=stage["filters"]["edge"];
    entry={{"name","edge"},{"inputs",{"linear"}},{"output","mask"},{"divisor",2},{"trialRadius",8}};
    const auto input=stage.get<wire::StageInput>();
    if(input.filters->at("edge").trialRadius!=8||nlohmann::json(input)!=stage)return 15;
    entry["trialRadius"]=9;
    try {
        (void)stage.get<wire::StageInput>();
        return 16;
    } catch(const std::invalid_argument& e) {
        if(!std::string_view(e.what()).ends_with(" at filters.edge.trialRadius"))return 17;
    }
    constexpr auto property=contract::find("camera.testOffset");
    static_assert(property&&static_cast<unsigned>(property->id)==1099);
    auto external=nlohmann::json::object().get<wire::Camera>();
    if(external.testOffset!=.5f)return 1;
    Evaluation e;
    if(e.scene.camera.testOffset!=.5f)return 2;
    if(!contract::assign(property->slot,e,{.75f,0,0,0}))return 3;
    if(contract::read(property->slot,e)->x!=.75f)return 4;
    const nlohmann::json coded=contract::toWire(e.scene.camera);
    if(coded.at("testOffset")!=.75)return 5;
    if(Camera::from(coded.get<wire::Camera>()).testOffset!=.75f)return 6;
    try {
        nlohmann::json bad={{"testOffset",10.01}};
        (void)bad.get<wire::Camera>();
    } catch(const std::invalid_argument&) { return 0; }
    return 7;
}
