// Release-only comparison of the real native sampler. Cold parsing, allocations,
// stable output checks and timed batches are independent measurements.
#include "runtime/Program.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <new>
#include <vector>

namespace {
thread_local size_t* allocationCount{};
using Timer=std::chrono::steady_clock;
using namespace studio;

template<class F>
double timeNs(F&& op) {
    auto start=Timer::now();
    op();
    return std::chrono::duration<double,std::nano>(Timer::now()-start).count();
}

double p(std::vector<double> v,double q) {
    std::sort(v.begin(),v.end());
    return v[size_t(std::ceil(q*v.size()))-1];
}
}

void* operator new(std::size_t n) {
    if(allocationCount)++*allocationCount;
    if(auto* p=std::malloc(n?n:1))return p;
    throw std::bad_alloc();
}
void operator delete(void* p)noexcept {std::free(p);}
void operator delete(void* p,std::size_t)noexcept {std::free(p);}
void* operator new[](std::size_t n) {return ::operator new(n);}
void operator delete[](void* p)noexcept {std::free(p);}
void operator delete[](void* p,std::size_t)noexcept {std::free(p);}

int main(int argc,char** argv)try {
    if(argc!=2)throw std::runtime_error("expected IR");
    const fs::path file=argv[1];
    std::ifstream stream(file,std::ios::binary);
    std::string text(std::istreambuf_iterator<char>{stream},{});
    const auto program=Program::decode(file,text);
    Evaluation e;
    program.init(e);
    std::vector<double> cold,hot;
    for(int i=0;i<6;++i){
        Program copy;
        const auto ns=timeNs([&]{copy=Program::decode(file,text);});
        if(i)cold.push_back(ns/1e6);
        if(copy.keyCount()!=program.keyCount())throw std::runtime_error("key count changed");
    }
    const auto frames=uint32_t(std::ceil(program.duration()*120.0))+1u;
    std::vector<float> times(frames);
    for(size_t i=0;i<times.size();++i)times[i]=float(double(i)/120.0);
    uint64_t fingerprint=14695981039346656037ull;
    size_t allocations=0;
    allocationCount=&allocations;
    for(float t:times) {
        program.evaluate(t,e);
        for(float v:{e.scene.camera.pivot.x,e.scene.camera.distance,e.scene.camera.fov,e.scene.light.sky,
                e.scene.light.key.x,e.scene.look.temperature,e.scene.look.exposure,e.scene.look.history,
                e.scene.target.x,e.scene.target.y,e.scene.target.z,e.pose.feet.x,e.pose.lookWeight,
                e.pose.rightRotation.w,e.pose.rightGrip,e.pose.rightWeight,e.scene.output.gain[1],
                e.scene.userValues[0][0],e.graph.effectStrength,e.scene.pressureScale})
            fingerprint=(fingerprint^std::bit_cast<uint32_t>(v))*1099511628211ull;
    }
    allocationCount=nullptr;
    constexpr size_t batches=31,repeat=16;
    for(size_t i=0;i<batches;++i) {
        const double ns=timeNs([&]{
            for(size_t j=0;j<repeat;++j)for(float t:times)program.evaluate(t,e);
        });
        hot.push_back(ns/(repeat*frames));
    }
    std::cout<<nlohmann::json{{"keyCount",program.keyCount()},{"tracks",program.trackCount()},
        {"frames",frames},{"iterations",batches*repeat*frames},{"newCalls",allocations},
        {"fingerprint",std::to_string(fingerprint)},{"decodeMs",p(cold,.5)},
        {"p50Ns",p(hot,.50)},{"p95Ns",p(hot,.95)},{"p99Ns",p(hot,.99)},
        {"batchesNs",hot},{"coldMs",cold}}.dump()<<'\n';
    return allocations?2:0;
} catch(const std::exception& e) {
    allocationCount=nullptr;
    std::cerr<<e.what()<<'\n';
    return 1;
}
