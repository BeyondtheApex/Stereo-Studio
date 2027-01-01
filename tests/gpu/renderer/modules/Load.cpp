#include "renderer/modules/Library.hpp"
#include "core/Path.hpp"
#include <windows.h>
#include <future>
#include <iostream>
#include <stdexcept>

namespace fs=std::filesystem;
namespace mods=studio::render::modules;
namespace {
using Lease=std::shared_ptr<const mods::Library>;
void check(bool good,const std::string& why){
    if(!good)throw std::runtime_error(why);
}
HMODULE module(const Lease& lease){
    HMODULE handle{};
    check(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|
          GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(lease->entry),&handle),
          "Function lost its implementation");
    return handle;
}
fs::path imagePath(HMODULE module){
    std::wstring buffer(32768,L'\0');
    const auto n=GetModuleFileNameW(module,buffer.data(),DWORD(buffer.size()));
    check(n&&n<buffer.size(),"Cannot read library path");
    return fs::path(buffer.substr(0,n));
}
fs::path origin(const Lease& lease){return imagePath(module(lease));}
int result(const Lease& lease){
    const auto answer=reinterpret_cast<int(*)()>(GetProcAddress(module(lease),"result"));
    check(answer!=nullptr,"Not a loader fixture");
    return answer();
}
void expectFailure(auto&& query,const std::string& expected){
    try{query();}
    catch(const std::exception& error){
        check(std::string(error.what()).contains(expected),std::string("Unexpected rejection: ")+error.what());
        std::cout<<"rejected "<<expected<<'\n';
        return;
    }
    throw std::runtime_error("Accepted invalid package: "+expected);
}
void activate(const fs::path& root){
    const auto package=root/L"staged";
    const auto select=[&](const char* name){
        // Entire implementations at one path must remain editable.
        if(fs::exists(package))fs::rename(package,root/(std::string("old-")+name));
        fs::copy(root/name,package,fs::copy_options::recursive);
    };
    constexpr auto path="passes/probe/pass.json";
    const auto current=[&]{return mods::load(package,path,1,1);};
    const auto attempt=[&](const char* name){return mods::load(root/name,path,1,1);};
    const auto imported=[](const wchar_t* name){return GetModuleHandleW(name)!=nullptr;};
    select("a");
    const auto first=mods::describe(package,path,1,1);
    check(first.name=="fixture.counter"&&first.viewMode=="single"&&first.maxBatch==1&&first.history&&
          first.implementation=="1.0"&&first.library.file=="pattern.dll"&&first.abi==1&&
          first.dependencies.size()==1&&first.requirements.size()==1&&
          first.requirements[0]=="VK_KHR_ray_query"&&first.manifestDigest.size()==64,
          "Metadata was not preserved");
    check(!imported(L"pattern.dll")&&!imported(L"render_counter_a.dll"),"Metadata query executed a DLL");
    expectFailure([&]{mods::describe(package,path,2,1);},"port contract");
    expectFailure([&]{mods::describe(package,path,1,2);},"configuration version");
    expectFailure([&]{attempt("absent");},"pattern.dll");
    expectFailure([&]{attempt("bad-main");},"DLL digest mismatch");
    expectFailure([&]{attempt("bad-private");},"DLL digest mismatch");
    expectFailure([&]{attempt("no-entry");},"studioRenderPass");
    expectFailure([&]{attempt("bad-image");},"Invalid x64 DLL");
    expectFailure([&]{attempt("uninstalled");},"STUDIO_MISSING_PASS_RUNTIME");
    check(!imported(L"pattern.dll")&&!imported(L"render_counter_a.dll")&&!imported(L"render_counter_b.dll"),
          "Failed installation leaked code");
    auto a=current();
    auto keep=a;
    const auto prior=origin(a);
    check(result(a)==41&&a->identity==first.identity&&prior.filename()==L"pattern.dll"&&
          !fs::equivalent(prior,package/L"passes/probe/pattern.dll"),"Implementation mapped from project");
    check(current()->entry==a->entry&&attempt("a")->entry==a->entry,"Duplicate mapping");
    auto pretty=attempt("pretty");
    check(pretty->manifestDigest!=a->manifestDigest&&pretty->identity==a->identity&&pretty->entry==a->entry,
          "Formatting changed implementation identity");
    pretty.reset();
    expectFailure([&]{attempt("bad-private");},"DLL digest mismatch");
    expectFailure([&]{attempt("bad-main");},"DLL digest mismatch");
    expectFailure([&]{attempt("collision");},"versioned DLL name");
    expectFailure([&]{attempt("undeclared");},"undeclared");
    expectFailure([&]{attempt("undeclared-delay");},"undeclared");
    expectFailure([&]{attempt("chain-missing");},"undeclared");
    check(result(a)==41,"An invalid candidate retired the active generation");
    select("b");
    std::vector<std::future<Lease>> jobs;
    for(int i=0;i<8;++i)jobs.emplace_back(std::async(std::launch::async,current));
    auto b=current();
    for(auto& job:jobs){
        auto peer=job.get();
        check(result(peer)==42&&peer->entry==b->entry,"Concurrent activation split a generation");
    }
    check(result(b)==42&&a->identity!=b->identity&&b->entry!=a->entry&&
          origin(b)!=prior&&result(a)==41,"Same-name update aliased old code");
    a.reset();
    check(result(keep)==41,"Outstanding reader lost old generation");
    keep.reset();
    check(!GetModuleHandleW(prior.c_str())&&result(b)==42&&imported(L"render_counter_a.dll"),
          "Old implementation or shared dependency retired out of order");
    select("c");
    auto c=current();
    check(result(c)==83&&result(b)==42&&imported(L"render_counter_a.dll")&&imported(L"render_counter_b.dll"),
          "Dependency versions did not coexist");
    b.reset();
    check(!imported(L"render_counter_a.dll")&&result(c)==83,"Previous dependency did not retire");
    c.reset();
    auto chain=attempt("chain");
    const auto importedA=GetModuleHandleW(L"render_probe_a.dll");
    const auto indirect=reinterpret_cast<int(*)()>(GetProcAddress(importedA,"result"));
    check(indirect&&indirect()==41&&result(chain)==83,"Incorrect transitive dependency order");
    chain.reset();
    check(!imported(L"render_probe_a.dll")&&!imported(L"render_counter_a.dll"),"Transitive import leaked");
    auto ext=attempt("external");
    check(result(ext)==41&&fs::equivalent(imagePath(GetModuleHandleW(L"render_counter_a.dll")),
          root/L"vendor/render_counter_a.dll"),"Located the wrong external runtime");
    ext.reset();
    check(!imported(L"pattern.dll")&&!imported(L"render_counter_a.dll")&&!imported(L"render_counter_b.dll"),
          "Last reader retained a library");
    std::cout<<"PASS same-name generation replacement, eight concurrent readers, last use and unload\n";
}
} // namespace
int wmain(int argc,wchar_t** argv)try{
    if(argc==2){activate(argv[1]);return 0;}
    if(argc==4&&std::wstring_view(argv[2])==L"--value"){
        auto pass=mods::load(argv[1],"passes/probe/pass.json",1,1);
        check(result(pass)==std::stoi(argv[3]),"Relocated pass result mismatch");
        return 0;
    }
    check(argc==3,"Expected a root and optional metadata path");
    auto m=mods::describe(argv[1],studio::pathText(argv[2]),1,1);
    std::cout<<m.name<<" "<<m.identity<<" "<<m.manifestDigest<<"\n";
    return 0;
}catch(const std::exception& error){
    std::cerr<<error.what()<<'\n';
    return 1;
}
