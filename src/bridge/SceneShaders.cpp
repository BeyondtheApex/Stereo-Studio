#include "SceneShaders.hpp"
#include "contracts/generated/RendererIRJson.hpp"
#include "contracts/Decode.hpp"
#include "core/Document.hpp"
#include "core/Digest.hpp"
#include "core/Words.hpp"
#include "renderer/Plan.hpp"
#include <vector>
#include <algorithm>
#include <set>
#include <stdexcept>

namespace studio::bridge {
namespace {
void require(bool ok,const std::string& message){
    if(!ok)throw std::invalid_argument("Scene shaders. "+message);
}
}
SceneShaders::SceneShaders(const std::filesystem::path& folder,std::string_view expectedDigest):
    path_(folder/"templates.json"){
    using namespace wire;
    const auto text=core::Document::readSource(path_,2*1024*1024);
    if(!expectedDigest.empty())
        require(assets::hexDigest(std::as_bytes(std::span(text)))==expectedDigest,"Damaged scene templates");
    const auto manifest=core::Document::parse(text);
    require(manifest.is_object()&&manifest.size()==3&&manifest.at("version")==1&&
        manifest.at("entries").is_object()&&!manifest.at("entries").empty()&&
        manifest.at("streams").is_object(),"Invalid template manifest");
    const auto data=folder/".studio",store=data/"renderer";
    for(const auto& item:std::filesystem::directory_iterator(folder)){
        const auto file=item.path().filename();
        require(!item.is_symlink()&&(file==".studio"?item.is_directory():
                item.is_regular_file()&&(file=="templates.json"||file=="manifest.json")),
                "Unexpected file in scene package");
    }
    for(const auto& item:std::filesystem::directory_iterator(data))
        require(!item.is_symlink()&&item.is_directory()&&item.path().filename()=="renderer",
                "Unexpected scene package data");
    std::set<std::string> expected;
    for(const auto& [name,doc]:manifest.at("entries").items()){
        constexpr std::string_view allowed="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789";
        require(!name.empty()&&name.size()<=128&&(name.front()<'0'||name.front()>'9')&&
                name.find_first_not_of(allowed)==name.npos,
                "Invalid entry name");
        auto s=doc.get<RenderShader>();
        expected.insert(s.module+".spv");
        entries_.emplace(name,std::move(s));
    }
    // A published scene package owns an immutable shader store. Reject
    // stale aliases, orphaned output and old file naming conventions.
    for(auto& item:std::filesystem::directory_iterator(store))
        require(!item.is_symlink()&&item.is_regular_file()&&expected.contains(item.path().filename().string()),
                "Unexpected shader file");
    for(const auto& [name,doc]:manifest.at("streams").items()){
        require(shader(name).stage==RenderStage::Vertex&&doc.is_object()&&doc.size()==2,
                name+" invalid vertex stream layout");
        RenderStream layout{};
        wire::detail::Record fields(doc,"Scene stream layout");
        fields.field("stride",layout.stride,true,{4,UINT32_MAX});
        fields.field("attributes",layout.attributes,true,{1,32});
        streams_.emplace(name,std::move(layout));
    }
    std::vector<render::UnboundShader> checks;
    checks.reserve(entries_.size());
    for(const auto& [name,entry]:entries_){
        auto layout=streams_.find(name);
        checks.push_back({entry,layout==streams_.end()?nullptr:&layout->second});
    }
    render::validateTemplates(checks,path_);
}
void SceneShaders::copyTo(const std::filesystem::path& folder)const{
    namespace fs=std::filesystem;
    const fs::path output=fs::path(".studio")/"renderer";
    fs::create_directories(folder/output);
    std::set<std::string> copied;
    for(const auto& [alias,shader]:entries_)if(copied.insert(shader.module).second){
        const auto name=output/(shader.module+".spv");
        fs::copy_file(moduleFilePath(path_.parent_path()/name),moduleFilePath(folder/name));
    }
    fs::copy_file(path_,folder/"templates.json");
}
const wire::RenderShader& SceneShaders::shader(std::string_view alias)const{
    auto it=entries_.find(alias);
    if(it==entries_.end())throw std::invalid_argument("Unknown scene shader "+std::string(alias));
    return it->second;
}
wire::RenderStream SceneShaders::stream(std::string_view alias,wire::RenderSlice view)const{
    auto it=streams_.find(alias);
    if(it==streams_.end())throw std::invalid_argument("Missing vertex stream for "+std::string(alias));
    auto result=it->second;
    result.view=view;
    return result;
}
wire::RenderShader SceneShaders::bind(std::string_view alias,std::span<const Slot> slots,
                                      std::span<const uint32_t> constants)const{
    auto bound=shader(alias);
    // A shader may use only a subset of the published names. Missing and
    // ambiguous retained inputs are errors, even if another shader uses them.
    for(auto& arg:bound.args){
        if(arg.access==wire::RenderAccess::Sampler)continue;
        auto slot=std::ranges::find(slots,arg.name,&Slot::name);
        require(slot!=slots.end(),std::string(alias)+" missing "+arg.name);
        require(std::ranges::find(slot+1,slots.end(),arg.name,&Slot::name)==slots.end(),
                std::string(alias)+" duplicate "+arg.name);
        arg.view=slot->view;
    }
    if(!bound.constants.empty()){
        require(constants.size()==bound.constants.size(),std::string(alias)+" push constant width");
        std::ranges::copy(constants,bound.constants.begin());
    }
    return bound;
}
}
