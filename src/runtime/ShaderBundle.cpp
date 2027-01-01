#include "ShaderBundle.hpp"
#include "contracts/generated/Gpu.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "bridge/SceneShaders.hpp"
#include "bridge/ScenePorts.hpp"
#include "contracts/generated/SceneEntries.hpp"
#include "core/Check.hpp"
#include "core/Document.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <iterator>

namespace studio {
namespace {
namespace fs=std::filesystem;
bridge::SceneShaders package(const ShaderInterface& shader,const fs::path& folder){
    const auto manifest=core::Document::read(folder/"manifest.json",65536).take();
    ensure(manifest.at("version")==2&&manifest.at("module")==shader.module,"Stale shader manifest");
    // ABI 3 ignores the two previously unused hand channels. Keep old
    // bundles playable, but make the old player reject new mask consumers.
    const auto abi=manifest.find("rendererABI");
    if(const auto layout=manifest.find("gpuLayout");layout!=manifest.end())
        ensure(layout->is_string()&&layout->get_ref<const std::string&>()==contract::gpu::digest,
               "Shader package GPU layout differs from this player");
    ensure(abi!=manifest.end()&&abi->is_number_integer()&&*abi>=contract::gpu::oldest&&*abi<=contract::gpu::version,
           "Stale shader ABI. Recompile with authoring/build.mjs");
    auto& fields=manifest.at("contract");
    const auto& params=shader.fields;
    ensure(fields.is_array()&&fields.size()==params.size(),"Shader parameter count mismatch");
    for(size_t i=0;i<params.size();++i){
        const auto& field=fields.at(i);
        ensure(field.is_array()&&field.size()==2&&field[0]==params[i].first&&field[1]==params[i].second,
               "Shader parameter layout mismatch");
    }
    ensure(bool(shader.filters)==manifest.contains("filters"),"Shader filter declarations mismatch");
    if(shader.filters)ensure(*shader.filters==manifest.at("filters").get<StageFilters>(),"Shader filter signatures mismatch");
    const auto& digest=manifest.at("templates").get_ref<const std::string&>();
    ensure(digest.size()==64,"Invalid shader template digest");
    bridge::SceneShaders library(folder,digest);
    // The generated manifest includes stages not selected in preview.
    using namespace contract::scene;
    size_t expected=std::size(sceneEntries);
    for(const auto& s:sceneEntries){
        auto& shader=library.shader(s.alias);
        ensure(shader.entry==s.entry&&shader.stage==s.stage&&bridge::ports::accepts(s.alias,shader),
               "Shader entry, stage or resource layout mismatch");
    }
    for(const auto& [name,kernel]:shader.signatures()){
        const auto alias="filter_"+name;
        auto& entry=library.shader(alias);
        ensure(bridge::ports::accepts(alias,entry),"Shader filter entry mismatch");
        ++expected;
    }
    ensure(library.size()==expected,"Unexpected shader stage count");
    return library;
}
}
void validateShaders(const ShaderInterface& shader,const std::filesystem::path& folder){
    package(shader,folder);
}
void saveShaders(const ShaderInterface& shader,const std::filesystem::path& source,
                 const std::filesystem::path& dest){
    const auto library=package(shader,source);
    if(fs::exists(dest)){
        validateShaders(shader,dest);
        return;
    }
    const auto stage=dest.parent_path()/(".install-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dest.parent_path());
    ensure(fs::create_directory(stage),"Cannot create shader staging directory");
    try{
        library.copyTo(stage);
        fs::copy_file(source/"manifest.json",stage/"manifest.json");
        validateShaders(shader,stage);
        fs::rename(stage,dest);
    }catch(...){
        std::error_code ignored;
        fs::remove_all(stage,ignored);
        throw;
    }
}
}
