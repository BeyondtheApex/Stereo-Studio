#include "Library.hpp"
#include "Package.hpp"
#include "core/Digest.hpp"
#include "core/Document.hpp"
#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace studio::render::modules {
namespace {
namespace fs=std::filesystem;
using Json=nlohmann::json;
using Key=std::string_view;

void check(bool good,const std::string& message){
    if(!good)throw std::invalid_argument(message);
}
void exact(const Json& object,std::initializer_list<const char*> keys,Key label){
    check(object.is_object()&&object.size()==keys.size()&&
          std::ranges::all_of(keys,[&](const char* key){return object.contains(key);}),
          "Invalid "+std::string(label)+" fields");
}
constexpr Key alphabet="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";
std::string token(const Json& value,Key field,size_t max=64){
    const auto& word=value.get_ref<const std::string&>();
    check(!word.empty()&&word.size()<=max&&word.find_first_not_of(alphabet)==word.npos,
          "Invalid "+std::string(field));
    return word;
}
std::uint32_t version(const Json& value,Key label){
    const double number=value.is_number()?value.get<double>():0;
    check(number>=1&&number<=UINT32_MAX&&number==std::trunc(number),"Invalid "+std::string(label));
    return static_cast<std::uint32_t>(number);
}
std::string lower(std::string s){
    for(char& c:s)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
    return s;
}
bool portable(Key part){
    if(part.empty()||part.size()>255||part.back()=='.'||part.back()==' '||
       part.find_first_of("\\<>:\"|?*")!=part.npos||
       std::ranges::any_of(part,[](unsigned char c){return c<' ';}))return false;
    auto base=lower(std::string(part.substr(0,part.find('.'))));
    while(!base.empty()&&base.back()==' ')base.pop_back();
    if(base=="con"||base=="conin$"||base=="conout$"||base=="aux"||base=="nul"||base=="prn")return false;
    if(!base.starts_with("com")&&!base.starts_with("lpt"))return true;
    const auto n=Key(base).substr(3);
    return !((n.size()==1&&n[0]>='0'&&n[0]<='9')||n=="¹"||n=="²"||n=="³");
}
void validatePath(Key name){
    check(name.size()<=1024&&name.ends_with(".json"),"Expected a relative .json manifest");
    while(true){
        const auto next=name.find('/');
        check(portable(name.substr(0,next)),"Expected a portable relative manifest path");
        if(next==name.npos)return;
        name.remove_prefix(next+1);
    }
}
Binary binary(const Json& value,bool allowExternal,std::set<std::string>& files){
    Binary out;
    if(allowExternal&&value.contains("external")){
        exact(value,{"file","sha256","external"},"dependency");
        out.external=token(value["external"],"external runtime directory variable");
        check(out.external[0]>='A'&&out.external[0]<='Z'&&
              out.external.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")==out.external.npos,
              "Invalid external runtime directory variable");
    }else exact(value,{"file","sha256"},"binary");
    out.file=token(value["file"],"DLL name",128);
    check(out.file.size()>4&&out.file.ends_with(".dll")&&portable(out.file)&&files.insert(lower(out.file)).second,
          "Invalid or duplicate DLL name "+out.file);
    out.sha256=token(value["sha256"],"DLL digest");
    check(out.sha256.size()==64&&out.sha256.find_first_not_of("0123456789abcdef")==out.sha256.npos,
          "Invalid DLL digest for "+out.file);
    return out;
}
} // namespace

namespace detail {
std::string fingerprint(std::string_view bytes){
    return assets::hexDigest(std::as_bytes(std::span(bytes)));
}
fs::path local(const fs::path& root,std::string_view name){
    auto base=fs::canonical(root.empty()?fs::path("."):root);
    const auto file=fs::canonical(base/utf8Path(name));
    const auto rel=file.lexically_relative(base);
    check(!rel.empty()&&*rel.begin()!=".."&&!rel.is_absolute()&&fs::is_regular_file(file),
          "File escapes package root or is not a regular file: "+std::string(name));
    return file;
}

static PassInfo declaration(const Json& m,bool named){
    PassInfo meta;
    meta.named=named;
    meta.abi=version(m["abi"],"ABI");
    meta.submitted=m["entry"]==(named?"studioSubmitPassByName":"studioSubmitPass");
    check(meta.abi==1&&(meta.submitted||m["entry"]==(named?"studioRenderPassByName":"studioRenderPass")),
          "Incompatible render pass entry or ABI");
    meta.entryName=m["entry"].get<std::string>();
    meta.name=token(m["name"],"render pass name");
    meta.contract=version(m["contract"],"contract");
    meta.configVersion=version(m["configVersion"],"configuration version");
    check(m["failure"]=="reject","Unsupported render pass failure policy");
    const auto& views=m["views"];
    exact(views,{"mode","maxBatch","history"},"views");
    meta.viewMode=token(views["mode"],"view mode");
    meta.maxBatch=version(views["maxBatch"],"maxBatch");
    meta.history=views["history"].get<bool>();
    check(meta.viewMode=="batch"?meta.maxBatch<=32:
        (meta.viewMode=="single"||meta.viewMode=="independent")&&meta.maxBatch==1,"Invalid view contract");
    const auto& required=m["requires"];
    check(required.is_array()&&required.size()<=64,"Invalid render pass requirements");
    std::set<std::string> names;
    for(auto& field:required){
        auto word=token(field,"requirement",255);
        check(names.insert(word).second,"Duplicate render pass requirement "+word);
        meta.requirements.push_back(std::move(word));
    }
    if(meta.submitted){
        const bool dx=names.contains("D3D12_RESOURCE"),opaque=names.contains("OPAQUE_WIN32_MEMORY");
        check(dx!=opaque&&dx==names.contains("D3D12_FENCE")&&opaque==names.contains("OPAQUE_WIN32_TIMELINE"),
              "Missing external memory or fence declaration, or mixed transports");
        meta.opaqueWin32=opaque;
    }
    return meta;
}

Package read(const fs::path& root,Key manifest)try{
    validatePath(manifest);
    const auto file=local(root,manifest);
    const auto bytes=core::Document::readSource(file,65536);
    auto m=core::Document::parse(bytes);
    check(m.is_object()&&m.contains("version"),"Invalid render pass manifest");
    const auto format=version(m["version"],"version");
    Json passes;
    if(format==1){
        exact(m,{"format","version","name","abi","entry","contract","configVersion","platform","architecture",
                 "implementation","library","dependencies","views","requires","failure"},"render pass manifest");
    }else{
        check(format==2,"Unsupported render pass manifest");
        exact(m,{"format","version","platform","architecture","implementation","library","dependencies","passes"},
              "render pass manifest");
        passes=std::move(m["passes"]);
        m.erase("passes");
        check(passes.is_array()&&!passes.empty(),"Expected a nonempty render pass list");
    }
    Package result;
    result.folder=file.parent_path();
    auto& meta=result.info;
    check(m["format"]=="studio-render-pass","Unsupported render pass manifest");
    check(m["platform"]=="windows"&&m["architecture"]=="x64","Unsupported platform or architecture");
    meta.implementation=token(m["implementation"],"implementation");
    std::set<std::string> files;
    meta.library=binary(m["library"],false,files);
    const auto& dependencies=m["dependencies"];
    check(dependencies.is_array()&&dependencies.size()<=64,"Invalid render pass dependencies");
    for(const auto& dep:dependencies)meta.dependencies.push_back(binary(dep,true,files));
    meta.manifestDigest=fingerprint(bytes);
    // A v2 image is identified by shared installation data. Editing another
    // member must not split the DLL or reset an unchanged temporal stream.
    meta.packageIdentity=fingerprint(m.dump());
    auto add=[&](const Json& item){
        auto pass=declaration(item,format==2);
        pass.identity=pass.named?fingerprint(meta.packageIdentity+item.dump()):meta.packageIdentity;
        const auto [it,inserted]=result.passes.try_emplace(pass.name,std::move(pass));
        check(inserted,"Duplicate render pass "+it->first);
    };
    if(format==1)add(m);
    else for(const auto& item:passes){
        exact(item,{"name","abi","entry","contract","configVersion","views","requires","failure"},"pass");
        add(item);
    }
    return result;
}catch(const std::exception& error){
    throw std::invalid_argument("Render pass "+std::string(manifest)+": "+error.what());
}

Metadata Package::select(Key name,std::uint32_t contract,std::uint32_t configVersion)const{
    if(name.empty()&&passes.size()==1&&!passes.begin()->second.named)name=passes.begin()->first;
    const auto it=passes.find(name);
    check(it!=passes.end(),"Unknown render pass "+std::string(name));
    const auto& pass=it->second;
    check(pass.contract==contract,"Incompatible port contract");
    check(pass.configVersion==configVersion,"Incompatible configuration version");
    return {pass,info};
}
} // namespace detail

Metadata describe(const fs::path& root,Key manifest,std::uint32_t contract,std::uint32_t configVersion,Key name){
    return detail::read(root,manifest).select(name,contract,configVersion);
}
} // namespace studio::render::modules
