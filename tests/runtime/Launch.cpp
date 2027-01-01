#include "runtime/Launch.hpp"
#include <iostream>
#include <stdexcept>

using namespace studio;
namespace {
void require(bool ok){
    if(!ok)throw std::runtime_error("Unexpected argument selection");
}
struct Result {
    Options options;
    LaunchRequest input;
    explicit Result(std::initializer_list<std::string> values){
        std::vector<std::string> words{"studio.exe"};
        words.insert(words.end(),values);
        std::vector<char*> args;
        for(auto& word:words)args.push_back(word.data());
        input=options.parse(static_cast<int>(args.size()),args.data());
    }
};
void reject(std::initializer_list<std::string> values,std::string_view reason){
    try{Result result(values);}
    catch(const std::exception& error){
        require(std::string_view(error.what()).contains(reason));
        return;
    }
    throw std::runtime_error("Invalid arguments were accepted");
}
}
int main()try{
    const Result local{"--ipc","my_preview-01","--view","pair","--style","ink"};
    require(local.input.sceneOption=="--ipc"&&local.options.ipc=="my_preview-01"&&
            local.options.view==2&&local.options.style==2);
    reject({"--ipc",""},"Invalid --ipc");
    reject({"--ipc",std::string(65,'x')},"Invalid --ipc");
    reject({"--ipc","../elsewhere"},"Invalid --ipc");
    reject({"--ipc","abc","--ipc","def"},"Repeated --ipc");
    const Result selective{"--headless","--frames","7","--api","14","--validate","--device","0",
        "--program","in.ir.json","--profile","--metrics","cost.csv","--warmup","2","--readback","out"};
    require(selective.input.sceneOption.empty()&&selective.options.frames==7&&selective.options.warmup==2);
    require(selective.options.headless&&selective.options.validate&&selective.options.profile);
    require(selective.options.metrics.filename()=="cost.csv"&&selective.options.ir.filename()=="in.ir.json");
    std::ostringstream help;
    Options::help(help);
    const auto description=help.str();
    for(const auto& field:contract::launchFields){
        require(contract::launchField(field.flag)==&field);
        require(description.contains(field.flag)&&description.contains(field.name));
        if(field.kind==contract::LaunchKind::Count||field.kind==contract::LaunchKind::Number){
            for(const auto value:{field.low,field.high})startup::checkValue(field,std::to_string(value));
            for(const auto value:{field.low-1,field.high+1}){
                bool refused=false;
                try{startup::checkValue(field,std::to_string(value));}
                catch(const std::invalid_argument&){refused=true;}
                require(refused);
            }
        }
    }
    const Result noInput{};
    require(noInput.options.loop&&noInput.input.sceneOption.empty());
    require(noInput.options.api==14&&noInput.options.gpu==UINT32_MAX&&noInput.options.workers==-1);
    require(noInput.options.extent.width==1280&&noInput.options.extent.height==720&&
            noInput.options.window.width==1440&&noInput.options.window.height==850&&
            noInput.options.shadow==2048&&noInput.options.sampleEvery==1);
    const Result explicitDefaults{"--headless","--device","0","--workers","0","--api","14",
                                  "--size","1280x720","--samples","1","--ipd","0"};
    require(explicitDefaults.options.ipd==0&&explicitDefaults.options.gpu==0&&
            explicitDefaults.options.workers==0&&explicitDefaults.options.samples==1);
    reject({"--budget-us","0"},"Invalid argument --budget-us");
    reject({"--samples","3"},"Invalid argument --samples");
    reject({"--workers","0.5"},"Expected an integer");
    reject({"--window","0x480"},"Invalid dimensions");
    const Result hold{"--no-loop"};
    require(!hold.options.loop&&hold.options.hold&&hold.input.sceneOption=="--no-loop");
    const Result first{"--headless","--no-capture","--workers","0","--frames","3","--loop"};
    require(first.input.sceneOption=="--no-capture"&&first.options.loop);
    reject({"--no-loop","--loop"},"--loop conflicts");
    reject({"--loop","--no-loop"},"--loop conflicts");
    reject({"--frames","1","--typo"},"Unknown option");
    reject({"--fps","nan","--fps","90"},"Invalid argument --fps");
    reject({"--preset","a","--preset","a"},"Only one --preset");
    const Result repeated{"--headless","--fps","60","--fps","90"};
    require(repeated.input.overrides.clock.displayHz==90);
    // Iterate the generated fields. A new option must never silently collide
    // with a shared launcher argument or lose an explicit zero.
    contract::clockFields([&](auto,auto flag,auto,double minimum,double maximum,auto,auto field) {
        for(double value:{minimum,maximum}){
            const Result explicitClock{"--headless",std::string(flag),std::to_string(value)};
            const auto* info=contract::launchField(flag);
            require(info&&info->low==minimum&&info->high==maximum);
            const auto& where=info->scope==contract::LaunchScope::Display?explicitClock.input.renderOption:
                                                                         explicitClock.input.sceneOption;
            require(where==flag);
            using Value=typename std::remove_cvref_t<decltype(explicitClock.input.overrides.clock.*field)>::value_type;
            require((explicitClock.input.overrides.clock.*field)==static_cast<Value>(value));
        }
    });
    std::cout<<"Argument scopes, explicit clocks, conflicts and duplicate policy passed\n";
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
