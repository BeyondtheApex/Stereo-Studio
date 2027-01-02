#include "Library.hpp"
#include "Package.hpp"
#include "core/Document.hpp"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace studio::render::modules {
namespace {
namespace fs=std::filesystem;
void check(bool ok,const std::string& reason){
    if(!ok)throw std::runtime_error(reason);
}

// Only selected, pinned bytes enter a private generation. The editable
// copies in the project are never mapped as code. This permits replacing the implementation
// at its original path while an older graph still owns a command or callback.
class Stage {
    fs::path folder;
    std::vector<fs::path> files;
public:
    Stage(){
        static std::atomic_uint64_t serial{};
        const auto base=fs::temp_directory_path();
        for(int i=0;i<128;++i){
            auto path=base/("studio-render-"+std::to_string(GetCurrentProcessId())+"-"+
                std::to_string(GetTickCount64())+"-"+std::to_string(++serial));
            if(fs::create_directory(path)){folder=std::move(path);return;}
        }
        throw std::runtime_error("Cannot reserve a private render pass directory");
    }
    Stage(const Stage&)=delete;
    ~Stage(){
        std::error_code ignored;
        for(auto& file:files)fs::remove(file,ignored);
        fs::remove(folder,ignored);
    }
    fs::path put(const std::string& name,std::string_view bytes){
        auto& file=files.emplace_back(folder/utf8Path(name));
        std::ofstream out;
        out.exceptions(std::ios::failbit|std::ios::badbit);
        out.open(file,std::ios::binary);
        out.write(bytes.data(),std::streamsize(bytes.size()));
        out.close();
        return file;
    }
};
fs::path resolve(const fs::path& package,const Binary& binary){
    if(binary.external.empty())return detail::local(package,binary.file);
    const auto variable=utf8Path(binary.external).native();
    std::wstring value(32768,L'\0');
    const auto size=GetEnvironmentVariableW(variable.c_str(),value.data(),DWORD(value.size()));
    check(size&&size<value.size(),"Set "+binary.external+" to the installed directory for "+binary.file);
    value.resize(size);
    const fs::path base(value);
    check(base.is_absolute(),"Expected absolute directory in "+binary.external);
    return detail::local(base,binary.file);
}

// Non-redistributable runtimes stay in the directory selected by the host.
struct Close {void operator()(HANDLE file)const noexcept{CloseHandle(file);}};
using Pin=std::unique_ptr<void,Close>;
Pin pin(const fs::path& file){
    auto handle=CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    check(handle!=INVALID_HANDLE_VALUE,"Cannot pin installed dependency "+pathText(file));
    return Pin(handle);
}

// All work here is cold. Serialize the check for an existing Windows module
// name with registration and final unload. A pass callback never runs here.
std::recursive_mutex& registration(){
    static std::recursive_mutex guard;
    return guard;
}
std::string key(std::string file){
    for(char& c:file)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
    return file;
}
struct Mapping {
    // A dependency may be shared across generations. Keep its original
    // staging directory intact until the last importing generation releases it.
    std::shared_ptr<Stage> stage;
    std::string digest;
    fs::path installed;
    HMODULE module{};
    Mapping(std::shared_ptr<Stage> files,const Binary& binary,const fs::path& path):
        stage(binary.external.empty()?std::move(files):nullptr),digest(binary.sha256){
        if(!binary.external.empty())installed=path;
        // All non-platform imports were pinned and explicitly loaded first.
        module=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!module){
            const auto code=GetLastError();
            throw std::runtime_error("Cannot load "+binary.file+" or a declared dependency, Win32="+std::to_string(code));
        }
    }
    Mapping(const Mapping&)=delete;
    ~Mapping(){
        std::lock_guard lock(registration());
        if(module)FreeLibrary(module);
    }
};
} // namespace

struct Library::Image {
    std::vector<std::shared_ptr<Mapping>> dependencies;
    std::shared_ptr<Mapping> implementation;
    void* resolve(const Metadata& meta)const{
        const auto module=implementation->module;
        auto address=reinterpret_cast<void*>(GetProcAddress(module,meta.entryName.c_str()));
        HMODULE source{};
        check(address&&GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(address),&source)&&
            source==module,"Missing local "+meta.entryName+" entry in "+meta.library.file);
        return address;
    }
    ~Image(){
        std::lock_guard lock(registration());
        implementation.reset();
        while(!dependencies.empty())dependencies.pop_back();
    }
};

Library::Library(Metadata data,std::shared_ptr<Image> image):
    Metadata(std::move(data)),owner(std::move(image)),entry(owner->resolve(*this)){}

std::shared_ptr<const Library> load(const fs::path& root,std::string_view manifest,
                                    std::uint32_t contract,std::uint32_t configVersion,std::string_view name)try{
    auto package=detail::read(root,manifest);
    auto meta=package.select(name,contract,configVersion);
    std::lock_guard lock(registration());
    static std::unordered_map<std::string,std::weak_ptr<Library::Image>> generations;
    static std::unordered_map<std::string,std::weak_ptr<Mapping>> dependencies;
    const auto expired=[](const auto& item){return item.second.expired();};
    std::erase_if(generations,expired);
    std::erase_if(dependencies,expired);
    auto image=generations[meta.packageIdentity].lock();

    // Revalidate the selected files even on cache hits. A valid installation
    // in another directory must not hide an absent or damaged distribution.
    const auto stage=image?nullptr:std::make_shared<Stage>();
    std::uint64_t total{};
    const auto count=meta.dependencies.size();
    std::vector<std::vector<size_t>> edges(count);
    std::vector<Pin> pins;
    auto checkFile=[&](const Binary& binary,size_t index,const Mapping* existing){
        try{
            const auto path=resolve(package.folder,binary);
            if(existing)check(binary.external.empty()?existing->installed.empty():existing->installed==path,
                              "Dependency already active at a different installation");
            if(!binary.external.empty())pins.push_back(pin(path));
            const auto bytes=core::Document::readSource(path,256u<<20);
            total+=bytes.size();
            check(total<=1ull<<30,"Render pass package exceeds 1 GiB");
            check(detail::fingerprint(bytes)==binary.sha256,"DLL digest mismatch");
            if(image)return fs::path{};
            auto direct=detail::checkImports(bytes,meta);
            if(index<count)edges[index]=std::move(direct);
            if(existing)return fs::path{};
            if(!binary.external.empty())return path;
            return stage->put(binary.file,bytes);
        }catch(const std::exception& error){
            throw std::runtime_error(binary.file+": "+error.what());
        }
    };
    const auto main=checkFile(meta.library,count,nullptr);
    // Windows resolves normal and delayed imports by basename. An explicit
    // directory alone cannot disambiguate two live incompatible helpers.
    // Refuse to bind to a previous version. Versioned dependency filenames
    // allow both deployments to coexist, even for delayed first use.
    check(!dependencies.contains(key(meta.library.file)),"Implementation name collides with a dependency");
    std::vector<fs::path> paths;
    std::vector<std::shared_ptr<Mapping>> held;
    for(const auto& dep:meta.dependencies){
        auto existing=dependencies[key(dep.file)].lock();
        const auto mapped=GetModuleHandleW(utf8Path(dep.file).c_str());
        check(existing?(existing->digest==dep.sha256&&mapped==existing->module):!mapped,
              "Dependency name already in use, publish a versioned DLL name: "+dep.file);
        paths.push_back(checkFile(dep,paths.size(),existing.get()));
        held.push_back(std::move(existing));
    }
    if(!image){
        image=std::make_shared<Library::Image>();
        // Resolve in import order even when the manifest is reordered, without
        // adding directories to the process search path. Delay imports only
        // require presence at first use and do not form immediate load edges.
        std::vector<unsigned char> state(count);
        auto open=[&](auto&& self,size_t i)->void{
            if(state[i]==2)return;
            const auto& dep=meta.dependencies[i];
            check(!state[i],"Circular immediate dependency at "+dep.file);
            state[i]=1;
            for(auto target:edges[i])self(self,target);
            if(!held[i]){
                held[i]=std::make_shared<Mapping>(stage,dep,paths[i]);
                dependencies[key(dep.file)]=held[i];
            }
            image->dependencies.push_back(std::move(held[i]));
            state[i]=2;
        };
        for(size_t i=0;i<count;++i)open(open,i);
        image->implementation=std::make_shared<Mapping>(stage,meta.library,main);
        generations[meta.packageIdentity]=image;
    }
    return std::shared_ptr<const Library>(new Library(std::move(meta),image));
}catch(const std::exception& error){
    throw std::runtime_error("Loading render pass "+std::string(manifest)+": "+error.what());
}

std::shared_ptr<const Library> Activation::open(const fs::path& root,const std::string& manifest,
                                                 const Metadata& planned){
    auto& first=opened[manifest];
    if(!first){
        first=load(root,manifest,planned.contract,planned.configVersion,planned.name);
        images.insert(first->owner.get());
    }
    // Compare before invoking any entry. A plan and its replacement may even
    // disagree on the query signature or on ownership of the queue.
    check(first->manifestDigest==planned.manifestDigest,"Render pass manifest changed after planning: "+manifest);
    if(first->identity==planned.identity)return first;
    return std::shared_ptr<const Library>(new Library(planned,first->owner));
}
} // namespace studio::render::modules
