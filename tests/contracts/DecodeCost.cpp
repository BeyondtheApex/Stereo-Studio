// Isolate field admission from parsing and application work. Only this
// diagnostic binary counts ordinary new calls, separately from the samples.
#include "core/Document.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>

namespace {
using Json=nlohmann::json;
using namespace studio;
using namespace studio::wire;
using Clock=std::chrono::steady_clock;
struct Allocations {size_t count{},bytes{};};
thread_local Allocations* requested{};

template<class F>
void measure(Json& result,std::string_view name,int count,F operation){
    const auto expected=operation();
    Json samples=Json::array();
    for(int i=0;i<count;++i){
        auto begin=Clock::now();
        auto value=operation();
        auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
        if(value!=expected)throw std::runtime_error("Unstable decoded record");
        samples.push_back(elapsed);
    }
    Allocations costs;
    requested=&costs;
    try{
        auto value=operation();
        requested=nullptr;
        if(value!=expected)throw std::runtime_error("Unstable allocation observation");
    }catch(...){requested=nullptr;throw;}
    result[name]={{"newCalls",costs.count},{"newBytes",costs.bytes},{"ms",samples}};
}

// Field groups overlap the complete typed record. Decode each group from
// the original immutable JSON tree without copying its subtrees.
template<class T>
void parts(Json& report,const Json& input,int count,std::string_view name){
    std::vector<const Json*> selected;
    auto collect=[&](const Json& actor){
        if(actor.contains("skeleton")&&actor.at("skeleton").contains(name))
            selected.push_back(&actor.at("skeleton").at(name));
    };
    collect(input);
    if(input.contains("cast"))for(const auto& actor:input.at("cast").at("roles"))collect(actor);
    if(selected.empty())return;
    measure(report,name,count,[&]{
        std::vector<T> rows;
        rows.reserve(selected.size());
        for(auto* segment:selected)segment->get_to(rows.emplace_back());
        return rows;
    });
}
}
void* operator new(std::size_t n){
    if(requested){++requested->count;requested->bytes+=n;}
    if(auto* p=std::malloc(n?n:1))return p;
    throw std::bad_alloc();
}
void operator delete(void* p)noexcept{std::free(p);}
void operator delete(void* p,std::size_t)noexcept{std::free(p);}
void* operator new[](std::size_t n){return ::operator new(n);}
void operator delete[](void* p)noexcept{::operator delete(p);}
void operator delete[](void* p,std::size_t)noexcept{::operator delete(p);}

int main(int argc,char** argv)try{
    if(argc!=3)throw std::invalid_argument("Expected a scene and an iteration count");
    const auto source=core::Document::readSource(utf8Path(argv[1]));
    const auto input=core::Document::parse(source);
    const int count=std::stoi(argv[2]);
    if(count<1||count>1000)throw std::invalid_argument("Invalid iteration count");
    Json report={{"bytes",source.size()},{"iterations",count}};
    measure(report,"parse",count,[&]{return core::Document::parse(source);});
    measure(report,"typed",count,[&]{return input.get<StudioDocument>();});
    if(input.contains("cast"))measure(report,"cast",count,[&]{return input.at("cast").get<CastInput>();});
    parts<std::vector<BoneInput>>(report,input,count,"bones");
    parts<std::vector<ExpressionInput>>(report,input,count,"expressions");
    parts<LocomotionInput>(report,input,count,"locomotion");
    std::cout<<report.dump(2)<<'\n';
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
