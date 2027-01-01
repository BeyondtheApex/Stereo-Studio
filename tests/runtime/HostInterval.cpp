#include "runtime/HostInterval.hpp"
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
static std::string report(const studio::HostInterval& probe){
    std::ostringstream result;
    probe.report(result);
    return result.str();
}

static uint64_t counter(const std::string& row,const std::string& name){
    const auto key=" "+name+"=";
    const auto at=row.find(key);
    if(at==std::string::npos)throw std::runtime_error("Missing "+name);
    return std::stoull(row.substr(at+key.size()));
}

static bool consistent(const std::string& row){
    if(counter(row,"available")!=1||counter(row,"scope_version")!=2)return false;
    for(const std::string suffix:{"cycles","user_100ns","kernel_100ns"}){
        if(counter(row,"process_"+suffix)<counter(row,"main_"+suffix))return false;
    }
    return true;
}
#endif

int main(){
    studio::HostInterval probe;
    std::ostringstream text;
    probe.end(15);
    probe.report(text);
    if(!text.str().empty())return 1;
    probe.begin(45);
    probe.begin(60);
    std::vector<uint32_t> pages(1024*1024,17);
    uint64_t result=0;
    for(uint32_t i=0;i<pages.size();++i)result+=pages[i]*i;
    probe.end(721);
    probe.end(900);
    probe.report(text);
    std::cout<<text.str()<<result<<"\n";
#ifdef _WIN32
    const auto row=text.str();
    if(!row.starts_with("host_interval first=45 frames=676 available=1 scope_version=2 ")||
       !consistent(row))return 2;
    for(auto name:{"process_cycles","main_cycles","initial_resident_bytes","final_resident_bytes",
                   "initial_private_bytes","final_private_bytes"}){
        if(!counter(row,name))return 3;
    }
    // Tiny intervals expose query ordering skew most often. The coarse
    // user/kernel counters may legitimately stay unchanged.
    for(unsigned i=0;i<128;++i){
        studio::HostInterval shortRun;
        shortRun.begin(i);
        shortRun.end(i+1);
        auto sample=report(shortRun);
        if(!consistent(sample)){
            std::cerr<<sample;
            return 5;
        }
    }
    // A different caller at end cannot supply a matching thread sample.
    // Joining before reporting avoids all concurrent access to the probe.
    studio::HostInterval switched;
    switched.begin(2);
    std::thread finisher([&]{switched.end(3);});
    finisher.join();
    if(report(switched)!="host_interval first=2 frames=1 available=0 scope_version=2\n")return 6;
#endif
    studio::HostInterval empty;
    empty.begin(30);
    empty.end(30);
    std::ostringstream ignored;
    empty.report(ignored);
    return ignored.str().empty()?0:4;
}
