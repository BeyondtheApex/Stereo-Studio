// Optional, out-of-process ADLX sampler. Reads current values only.
// Use the same monotonic clock as the player's frame_start_ns column.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include "ADLXHelper/Windows/Cpp/ADLXHelper.h"
#include "Include/IPerformanceMonitoring.h"
#include <charconv>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

using namespace adlx;
namespace {
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;
using Ns=std::chrono::nanoseconds;
void check(ADLX_RESULT r,const char* method){
    if(ADLX_FAILED(r))throw std::runtime_error(std::string(method)+" failed ("+std::to_string(int(r))+")");
}
int integer(std::string_view s,int lo,int hi){
    int result{};
    const auto end=s.data()+s.size();
    auto [ptr,ec]=std::from_chars(s.data(),end,result);
    if(ec!=std::errc{}||ptr!=end||result<lo||result>hi)throw std::invalid_argument("Invalid interval or count");
    return result;
}
bool stop(HANDLE pipe){
    DWORD n{};
    return !PeekNamedPipe(pipe,nullptr,0,nullptr,&n,nullptr)||n;
}
void sample(IADLXGPUMetrics* m){
    auto emit=[]<class V>(auto result,V v){
        std::cout<<',';
        if(ADLX_SUCCEEDED(result))std::cout<<v;
    };
    adlx_int64 ms{};
    adlx_int i{};
    adlx_double d{};
    auto r=m->TimeStamp(&ms);emit(r,ms);
    r=m->GPUClockSpeed(&i);emit(r,i);
    r=m->GPUVRAMClockSpeed(&i);emit(r,i);
    r=m->GPUUsage(&d);emit(r,d);
    r=m->GPUPower(&d);emit(r,d);
    r=m->GPUTotalBoardPower(&d);emit(r,d);
    r=m->GPUTemperature(&d);emit(r,d);
    r=m->GPUHotspotTemperature(&d);emit(r,d);
    r=m->GPUVoltage(&i);emit(r,i);
}
int run(int argc,char** argv){
    std::string_view device;
    int count=100,period=50;
    bool list=false,pipe=false;
    for(int i=1;i<argc;++i){
        std::string_view arg=argv[i];
        if(arg=="--list")list=true;
        else if(arg=="--pipe")pipe=true;
        else if(arg=="--gpu"&&i+1<argc)device=argv[++i];
        else if(arg=="--samples"&&i+1<argc)count=integer(argv[++i],1,360000);
        else if(arg=="--interval-ms"&&i+1<argc)period=integer(argv[++i],10,2000);
        else throw std::invalid_argument("amd-sample [--list] [--gpu NAME] [--samples N] [--interval-ms N] [--pipe]");
    }
    HANDLE input=GetStdHandle(STD_INPUT_HANDLE);
    if(pipe&&GetFileType(input)!=FILE_TYPE_PIPE)throw std::invalid_argument("--pipe expects a pipe on stdin");
    check(g_ADLX.Initialize(),"ADLX");
    auto* system=g_ADLX.GetSystemServices();
    IADLXGPUListPtr gpus;
    check(system->GetGPUs(&gpus),"GetGPUs");
    IADLXGPUPtr gpu;
    for(auto j=gpus->Begin();j<gpus->End();++j){
        IADLXGPUPtr item;
        check(gpus->At(j,&item),"At");
        const char* name=nullptr;
        check(item->Name(&name),"Name");
        if(list){std::cout<<name<<'\n';continue;}
        if(!device.empty()&&name!=device)continue;
        if(gpu)throw std::runtime_error("Ambiguous adapter. Select a unique name from --list");
        gpu=item;
        std::cerr<<"device="<<name<<'\n';
    }
    if(list)return 0;
    if(!gpu)throw std::runtime_error("Adapter unavailable. See --list");
    IADLXPerformanceMonitoringServicesPtr monitor;
    check(system->GetPerformanceMonitoringServices(&monitor),"GetPerformanceMonitoringServices");
    std::cout<<"start_ns,end_ns,driver_ms,core_mhz,vram_mhz,usage_pct,gpu_w,board_w,edge_c,hotspot_c,mv\n";
    std::cout.precision(9);
    auto due=Clock::now();
    for(int j=0;j<count&&(!pipe||!stop(input));++j){
        IADLXGPUMetricsPtr metrics;
        const auto t0=Clock::now();
        const auto result=monitor->GetCurrentGPUMetrics(gpu,&metrics);
        const auto t1=Clock::now();
        check(result,"GetCurrentGPUMetrics");
        std::cout<<Ns(t0.time_since_epoch()).count()<<','<<Ns(t1.time_since_epoch()).count();
        sample(metrics);
        std::cout<<std::endl;
        if(!std::cout)throw std::runtime_error("Cannot write metric samples");
        due+=std::chrono::milliseconds(period);
        if(due<t1)due=t1+std::chrono::milliseconds(period);
        if(j+1<count)std::this_thread::sleep_until(due);
    }
    return 0;
}
}
int main(int argc,char** argv){
    try{return run(argc,argv);}
    catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
