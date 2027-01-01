#pragma once
#include "contracts/generated/ClockValues.hpp"
#include <algorithm>
#include <array>
#include <iomanip>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace studio::startup {

// Only cold startup retains the sparse request and its provenance. The
// scheduler, camera and solver read ClockValues directly.
struct Overrides {
    std::optional<std::string> preset;
    wire::ClockRequest clock;
    std::array<bool,contract::clockCount> fromProject{};

    template<class ParseNumber>
    bool parseClock(std::string_view arg,ParseNumber&& parse,bool project=false) {
        bool found=false;
        size_t index=0;
        contract::clockFields([&](std::string_view,std::string_view flag,std::string_view,
                                  double lo,double hi,auto,auto field){
            const auto current=index++;
            if(arg!=flag)return;
            using Value=typename std::remove_cvref_t<decltype(clock.*field)>::value_type;
            clock.*field=static_cast<Value>(parse(lo,hi));
            fromProject[current]=project;
            found=true;
        });
        return found;
    }
};

enum class Origin {Default,Program,Preset,CommandLine,Project};
inline constexpr std::string_view label(Origin value) noexcept {
    switch(value){
    case Origin::Default:return "default";
    case Origin::Program:return "program";
    case Origin::Preset:return "preset";
    case Origin::CommandLine:return "cli";
    case Origin::Project:return "project";
    }
    return {};
}

struct Selection {
    contract::ClockValues clock{};
    wire::SimulationMode simulation=contract::defaultSimulation;
    Origin simulationSource=Origin::Default;
    std::array<Origin,contract::clockCount> origins{};
    std::optional<std::string> preset;

    void describe(std::ostream& out)const{
        out<<"runtime";
        if(preset)out<<" preset="<<std::quoted(*preset);
        out<<" simulation="<<wire::SimulationModeNames[static_cast<size_t>(simulation)]
           <<" simulation_source="<<label(simulationSource);
        size_t i=0;
        contract::clockFields([&](std::string_view name,auto,auto,auto,auto,auto field,auto){
            out<<" "<<name<<"="<<clock.*field<<" "<<name<<"_source="<<label(origins[i++]);
        });
        out<<'\n';
    }
};

// Validate references even in inactive presets at admission. A command-line
// selector must never hide an invalid default or an ambiguous definition.
inline void validate(const wire::RuntimePlan& plan) {
    if(plan.presets){
        const auto& presets=*plan.presets;
        for(auto it=presets.begin();it!=presets.end();++it){
            if(std::find_if(presets.begin(),it,[&](const auto& p){return p.name==it->name;})!=it)
                throw std::invalid_argument("Duplicate runtime preset: "+it->name);
        }
    }
    if(plan.defaultPreset&&(!plan.presets||
        std::ranges::find(*plan.presets,*plan.defaultPreset,&wire::RuntimePreset::name)==plan.presets->end()))
        throw std::invalid_argument("Unknown runtime.defaultPreset: "+*plan.defaultPreset);
}

inline Selection resolve(const wire::RuntimePlan* plan,const Overrides& args) {
    Selection selection;
    auto apply=[&](const wire::ClockRequest& request,Origin origin){
        size_t index=0;
        contract::clockFields([&](auto,auto,auto,auto,auto,auto dest,auto source){
            if(const auto& value=request.*source;value.has_value()){
                selection.clock.*dest=*value;
                selection.origins[index]=origin==Origin::CommandLine&&args.fromProject[index]?Origin::Project:origin;
            }
            ++index;
        });
    };
    auto settings=[&](const wire::RuntimeSettings& values,Origin origin){
        if(values.clock)apply(*values.clock,origin);
        if(values.simulation){
            selection.simulation=*values.simulation;
            selection.simulationSource=origin;
        }
    };
    selection.preset=args.preset;
    if(plan){
        if(!selection.preset)selection.preset=plan->defaultPreset;
        if(plan->base)settings(*plan->base,Origin::Program);
    }
    if(selection.preset){
        auto fail=[&]{throw std::invalid_argument("Unknown --preset: "+*selection.preset);};
        if(!plan||!plan->presets)fail();
        const auto& presets=*plan->presets;
        auto found=std::ranges::find(presets,*selection.preset,&wire::RuntimePreset::name);
        if(found==presets.end())fail();
        settings(found->settings,Origin::Preset);
    }
    apply(args.clock,Origin::CommandLine);
    return selection;
}
} // namespace studio::startup
