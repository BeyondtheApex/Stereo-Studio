#include "assets/Inputs.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "runtime/LaunchValue.hpp"
#include <optional>
#include "native/Module.h"
#include "physics/Physics.hpp"
#include "core/Document.hpp"
#include "runtime/Player.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs=std::filesystem;
using Json=nlohmann::json;
using studio::Argument;
using studio::pathText;
using studio::utf8Path;
using Clock=std::chrono::steady_clock;

void require(bool ok,const std::string& message){
    if(!ok)throw std::invalid_argument(message);
}
void checkText(std::string_view s){
    require(!s.empty()&&s.find_first_of("\r\n\0",0,3)==s.npos,"Invalid launch text");
}
std::string text(const Json& value){
    const auto& s=value.get_ref<const std::string&>();
    checkText(s);
    return s;
}
struct LaunchLimits : studio::core::DocumentLimits {
    // events.sources[i].frames[j] is the deepest scalar in the request.
    static constexpr size_t levels=6;
    static constexpr auto tooDeep="Launch request nested too deeply";
    static constexpr auto duplicate="Duplicate launch property";
    void open(size_t depth,bool)const{require(depth+1<levels,tooDeep);}
    void key(size_t depth,std::string_view name)const{
        require(depth+1<levels,tooDeep);
        checkText(name);
    }
};
Json read(const fs::path& file){
    auto bytes=studio::assets::Inputs{}.read(file,1024*1024);
    return studio::core::Document::parse<LaunchLimits>(bytes);
}

std::string fingerprint(const fs::path& file,size_t limit){
    studio::assets::Inputs inputs;
    inputs.read(file,limit);
    constexpr char hex[]="0123456789abcdef";
    std::string result;
    for(const auto byte:inputs.files().front().content){
        result+=hex[byte>>4];
        result+=hex[byte&15];
    }
    return result;
}

fs::path relativeInput(const std::string& name){
    const auto relative=utf8Path(name);
    require(!relative.has_root_path()&&name.find(':')==name.npos&&
            std::ranges::find(relative,fs::path(".."))==relative.end(),"Expected project-relative input");
    return relative;
}
bool pathInput(studio::contract::LaunchKey key){
    using enum studio::contract::LaunchKey;
    return key==InputCommandReplay||key==InputBindings||key==SceneAvatar||key==SceneShaders;
}
void checkInput(const fs::path& path,bool folder){
    if(folder){
        const auto manifest=path/"templates.json";
        require(fs::is_directory(path)&&fs::is_regular_file(manifest)&&!fs::is_symlink(manifest),
                "Expected scene shader directory: "+pathText(path));
    }else require(fs::is_regular_file(path),"Expected launch input file: "+pathText(path));
}
fs::path localInput(const fs::path& directory,const std::string& name,bool folder=false){
    const auto root=fs::canonical(directory);
    const auto file=fs::canonical(root/relativeInput(name));
    const auto local=file.lexically_relative(root);
    require(!local.empty()&&*local.begin()!="..","Input escapes root: "+name);
    checkInput(file,folder);
    return file;
}

// Only project-relative regular files may cross the native module boundary.
// A compiled program is adjacent to its receipt and can outlive the TS sources.
fs::path input(const fs::path& project,const Json& ref,bool library){
    const bool generated=!library&&!ref.contains("file");
    require(ref.is_object()&&ref.size()==(generated?1u:2u),"Unexpected input properties");
    const auto name=generated?"program.ir.json":text(ref.at("file"));
    const auto file=localInput(generated?fs::current_path():project,name);
    require(library?_wcsicmp(file.extension().c_str(),L".dll")==0:pathText(file).ends_with(".ir.json"),
            "Wrong input extension: "+name);
    // The player applies the tighter scene/compute budget once it has
    // identified the domain. This preflight also covers renderer sessions.
    const auto limit=library?256u*1024*1024:studio::core::Document::limit;
    require(fingerprint(file,limit)==text(ref.at("sha256")),"Input digest mismatch: "+name);
    return file;
}

struct Command {
    std::vector<std::string> words;
    std::vector<Argument> tags;
    std::vector<fs::path> modules;
    std::optional<studio::wire::HostSurfaces> surfaces;
    std::optional<studio::wire::LaunchEvents> events;
    std::optional<studio::PhysicsProvider> solver;
    fs::path solverFile;
    std::string commandReplaySha256;

    void add(std::string word,Argument tag){
        words.push_back(std::move(word));
        tags.push_back(tag);
    }
    Command(const fs::path& exe,const fs::path& file,const Json& request){
        const bool hasDigest=request.contains("commandReplaySha256");
        require(request.is_object()&&request.size()==5u+request.contains("surfaces")+request.contains("solver")+
                request.contains("events")+hasDigest&&
                request.at("contracts")==STUDIO_LAUNCH_CONTRACT,
                "Launch contract mismatch. Rebuild the host and prepare the project again");
        if(request.contains("events"))events=request.at("events").get<studio::wire::LaunchEvents>();
        if(request.contains("surfaces"))surfaces=request.at("surfaces").get<studio::wire::HostSurfaces>();
        // A frozen package anchors every relative project input to its receipt.
        // Keep ordinary prepared requests tied to their absolute source roots.
        const auto& root=text(request.at("project"));
        const auto project=root=="."?file.parent_path():utf8Path(root);
        require(project.is_absolute(),"Expected absolute project root or packaged directory");
        const auto program=input(project,request.at("program"),false);
        const auto& libraries=request.at("modules");
        require(libraries.is_array(),"Expected module list");
        for(const auto& ref:libraries){
            auto dll=input(project,ref,true);
            for(const auto& other:modules)require(!fs::equivalent(dll,other),"Duplicate native module");
            modules.push_back(std::move(dll));
        }
        if(request.contains("solver")){
            const auto& selection=request.at("solver");
            if(selection=="none")solver=studio::PhysicsProvider::disabled();
            else if(selection=="physx")solver.emplace();
            else{
                require(selection.is_object(),"Expected solver none, physx or a trusted project module");
                solverFile=input(project,selection,true);
                for(const auto& dll:modules)
                    require(!fs::equivalent(solverFile,dll),"Duplicate solver and native module");
                solver.emplace([project,selection]{
                    // Retry the same receipt on each cold activation. Never
                    // load replacement bytes under an admitted fingerprint.
                    return input(project,selection,true);
                });
            }
        }
        add(pathText(exe),Argument::Value);
        add("--program",Argument::Project);
        add(pathText(program),Argument::Value);
        const auto& options=request.at("options");
        require(options.is_object(),"Expected launch options");
        for(const auto& [key,sources]:options.items()){
            require(key.starts_with("--")&&key.size()>2&&key!="--program"&&key!="--help"&&
                    key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-",2)==key.npos,
                    "Invalid or reserved launch option: "+key);
            const auto* field=studio::contract::launchField(key);
            require(field,"Unknown launch option: "+key);
            require(sources.is_object()&&!sources.empty(),"Missing source for "+key);
            for(const auto& [origin,v]:sources.items()){
                require(origin=="project"||origin=="cli","Unknown source for "+key);
                if(v==false){
                    // Only the command line can clear a non-switch request.
                    require(origin=="cli"||field->kind==studio::contract::LaunchKind::Switch,
                            "Missing project value for "+key);
                    continue;
                }
                if(v==true)require(field->kind==studio::contract::LaunchKind::Switch,"Missing value for "+key);
                else{
                    require(field->kind!=studio::contract::LaunchKind::Switch,"Unexpected value after "+key);
                    const auto value=text(v);
                    studio::startup::checkValue(*field,value);
                    if(origin=="project"&&pathInput(field->key))relativeInput(value);
                }
            }
            const bool cli=sources.contains("cli");
            const auto& value=sources.at(cli?"cli":"project");
            if(value==false)continue;
            add(key,cli?Argument::CommandLine:Argument::Project);
            if(value==true)continue;
            // An output must not truncate its own request, program or module.
            auto word=text(value);
            if(pathInput(field->key)){
                using enum studio::contract::LaunchKey;
                const bool frozen=root==".";
                const bool replay=field->key==InputCommandReplay;
                const bool folder=field->key==SceneShaders;
                if(replay){
                    require(!frozen||hasDigest,"Missing frozen command tape digest");
                    if(hasDigest){
                        commandReplaySha256=text(request.at("commandReplaySha256"));
                        require(commandReplaySha256.size()==64&&
                                commandReplaySha256.find_first_not_of("0123456789abcdef")==std::string::npos,
                                "Invalid command tape digest");
                    }
                }
                if(cli&&!frozen&&utf8Path(word).is_absolute()){
                    const auto path=fs::canonical(utf8Path(word));
                    checkInput(path,folder);
                    word=pathText(path);
                }else{
                    // Legacy relative command and operator inputs used the receipt directory.
                    require(!replay||frozen||!cli||!hasDigest,"Expected absolute CLI command tape path");
                    const bool relativeToReceipt=cli||(replay&&!hasDigest);
                    word=pathText(localInput(relativeToReceipt?file.parent_path():project,word,folder));
                }
            }
            std::error_code ec;
            const auto path=utf8Path(word);
            if(fs::is_regular_file(path,ec)){
                for(const auto& reserved:{file,program,exe})
                    require(!fs::equivalent(path,reserved),"Launch input alias: "+word);
                for(const auto& dll:modules)
                    require(!fs::equivalent(path,dll),"Launch module alias: "+word);
                require(solverFile.empty()||!fs::equivalent(path,solverFile),"Launch solver alias: "+word);
            }
            add(std::move(word),Argument::Value);
        }
        require(!hasDigest||!commandReplaySha256.empty(),"Unused command tape digest");
    }
    int invoke(bool check,Clock::time_point entry){
        std::vector<char*> argv;
        for(auto& word:words)argv.push_back(word.data());
        const auto argc=static_cast<int>(argv.size());
        const studio::PlayerHost host{.modules=modules,.arguments=tags,.surfaces=surfaces?&*surfaces:nullptr,
                                      .entry=entry,.solver=solver?&*solver:nullptr,.events=events?&*events:nullptr,
                                      .commandReplaySha256=commandReplaySha256};
        if(!check)return studio::run(argc,argv.data(),host);
        const auto start=Clock::now();
        studio::checkLaunch(argc,argv.data(),host);
        std::cout<<"launch_checked_ms="<<std::chrono::duration<double,std::milli>(Clock::now()-start).count()<<'\n';
        return 0;
    }
};
} // namespace

int wmain(int argc,wchar_t** argv)try{
    const auto start=Clock::now();
    const bool check=argc==3&&std::wstring_view(argv[1])==L"--check";
    require(check||argc==2,"Usage: studio_host.exe [--check] launch.json");
    const auto exe=fs::canonical(argv[0]),file=fs::canonical(argv[argc-1]);
    fs::current_path(file.parent_path());
    auto request=read(file);
    Command command(exe,file,request);
    request["native_abi"]=STUDIO_ABI;
    request["verify_ms"]=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    std::cout<<"launch_host "<<request.dump()<<std::endl;
    return command.invoke(check,start);
}catch(const std::exception& error){
    std::cerr<<"Launch host failed. "<<error.what()<<std::endl;
    return 1;
}
