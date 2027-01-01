// Observe the real provider through the same cold host binding used by the
// launcher. The only fault is the public per-step maximum pair count.
#include "runtime/Player.hpp"
#include "physics/Physics.hpp"
#include <windows.h>
#include <array>
#include <bit>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>

#if defined(STUDIO_SOLVER_BUILTIN)
extern "C" const StudioSolver* studio_solver_v1(uint32_t,uint32_t)noexcept;
#endif

namespace {
struct Observation {
    StudioSolverState state{};
    StudioSolverReceipt receipt{};
    float target[3]{};
    uint32_t grip{},capacity{};
};

// One process, one player and one serialized fixed writer. No callbacks
// access the trace after run returns. File I/O stays outside the frame loop.
std::array<Observation,4096> trace;
size_t count{};
bool overflow{};
uint64_t blocked{},held{};
bool choose{};
const StudioSolver* source{};
StudioSolver table{};

uint32_t observe(void* scene,const StudioSolverInput* original,StudioSolverState* state,
                 StudioSolverFailure* failure)noexcept{
    if(count==trace.size()){
        overflow=true;
        return source->step(scene,original,state,failure);
    }
    auto& row=trace[count];
    const auto next=count+1;
    auto command=*original;
    if(choose&&count>=2){
        const auto& a=trace[count-2].state;
        const auto& b=trace[count-1].state;
        if(a.contacts.valid&&b.contacts.valid&&b.contacts.pairCount){
            if(!blocked&&a.contacts.handTable&&b.contacts.handTable&&!command.grip)blocked=next;
            if(!held&&a.grabbed&&b.grabbed&&command.grip)held=next;
        }
    }
    if(next==blocked||next==held)command.maxContactPairs=0;
    if(!command.receipt)command.receipt=&row.receipt;
    auto result=source->step(scene,&command,state,failure);
    if(result){
        row.state=*state;
        row.receipt=*command.receipt;
        for(int i=0;i<3;++i)row.target[i]=command.target[i];
        row.grip=command.grip;
        row.capacity=command.maxContactPairs;
        ++count;
    }
    return result;
}

const StudioSolver* query(uint32_t abi,uint32_t layout)noexcept{
    return abi==STUDIO_SOLVER_ABI&&layout==STUDIO_SOLVER_LAYOUT?&table:nullptr;
}

void write(const std::filesystem::path& file){
    std::ofstream out(file);
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out<<"tick,generation,topology,grip,capacity,target_x,target_y,target_z,hand_x,hand_y,hand_z,"
         "prop_x,prop_y,prop_z,vx,vy,vz,sampled,valid,status,pairs,required_bytes,decoded,"
         "table,prop_table,contact,enter,exit,cancelled,grabbed,grab,release,id,device,"
         "requested,applied,feedback,received_ns,applied_ns,feedback_ns\n"<<std::setprecision(9);
    auto xyz=[&](const auto& v){for(auto x:v)out<<','<<x;};
    for(size_t i=0;i<count;++i){
        const auto& r=trace[i];
        const auto& s=r.state;
        const auto& c=s.contacts;
        const auto& f=r.receipt;
        out<<s.tick<<','<<s.generation<<','<<s.topology<<','<<r.grip<<','<<r.capacity;
        xyz(r.target);xyz(s.hand.position);xyz(s.prop.position);xyz(s.prop.linearVelocity);
        out<<','<<+c.sampled<<','<<+c.valid<<','<<c.status<<','<<c.pairCount<<','<<c.requiredBytes<<','<<c.decodedPairs
           <<','<<+c.handTable<<','<<+c.propTable<<','<<+c.handProp<<','<<+c.entered<<','<<+c.exited
           <<','<<+c.cancelled<<','<<+s.grabbed<<','<<+s.justGrabbed<<','<<+s.justReleased<<','<<s.grabbedId
           <<','<<+s.gpu.deviceSolved<<','<<f.requestedTick<<','<<f.appliedTick<<','<<f.feedbackTick
           <<','<<f.receivedNs<<','<<f.appliedNs<<','<<f.feedbackNs<<'\n';
    }
    out.close();
}
}

int contactProbe(int argc,char** argv,studio::PlayerHost host,const std::filesystem::path& file){
#if defined(STUDIO_SOLVER_MODULE)
    struct Library {
        HMODULE module=LoadLibraryExW(L"studio_physx.dll",nullptr,LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
        ~Library(){if(module)FreeLibrary(module);}
    } library;
    if(!library.module)throw std::runtime_error("Contact provider not installed");
    auto entry=std::bit_cast<StudioSolverQuery>(GetProcAddress(library.module,"studio_solver_v1"));
#else
    auto entry=studio_solver_v1;
#endif
    source=entry?entry(STUDIO_SOLVER_ABI,STUDIO_SOLVER_LAYOUT):nullptr;
    if(!source||source->size!=sizeof(table)||!source->step)throw std::runtime_error("Missing contact provider ABI");
    table=*source;
    table.step=observe;
    if(auto mode=std::getenv("STUDIO_TEST_PAIR_LIMIT")){
        choose=std::string_view(mode)=="auto";
        if(!choose){
            char* end{};
            blocked=std::strtoull(mode,&end,10);
            if(!blocked||*end!=',')throw std::invalid_argument("Expected a pair of fault ticks");
            held=std::strtoull(end+1,&end,10);
            if(held<=blocked||*end)throw std::invalid_argument("Unordered fault ticks");
        }
    }
    studio::PhysicsProvider provider{studio::PhysicsSdk{query}};
    host.solver=&provider;
    const int result=studio::run(argc,argv,host);
    if(overflow)throw std::runtime_error("Contact observation trace full");
    write(file);
    std::cout<<"contact_probe ticks="<<count<<" blocked="<<blocked<<" held="<<held<<'\n';
    return result;
}
