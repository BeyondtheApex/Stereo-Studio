#include "Device.hpp"
#include "ReadScene.hpp"
#include <thread>

namespace {
using namespace studio_test;

double us(Clock::time_point start) {
    return std::chrono::duration<double,std::micro>(Clock::now()-start).count();
}

// Exactly one read races each reuse. No polling while the solver is active.
// The wait until the thread wakes is excluded from its latest() latency.
struct Reader {
    SimulationStream& stream;
    std::atomic_uint phase{};
    uint64_t sequence{};
    double micros{};
    std::jthread worker;
    explicit Reader(SimulationStream& s):stream(s),worker([this]{
        for(;;) {
            phase.wait(0);
            if(phase.load()==2)return;
            auto start=Clock::now();
            auto sample=stream.latest();
            micros=us(start);
            sequence=sample?sample->sequence:0;
            sample.reset();
            phase.store(0);
            phase.notify_one();
        }
    }) {}
    void wake(){phase.store(1);phase.notify_one();}
    void join(uint64_t expected){
        phase.wait(1);
        check(sequence==expected,"Reader saw a stale or missing sample");
    }
    ~Reader(){
        phase.wait(1);
        phase.store(2);
        phase.notify_one();
    }
};

void exercise(const PhysicsSdk& sdk,const PhysicsDevice& d,PhysicsBackend backend,
              unsigned n,unsigned samples,FILE* csv) {
    PhysicsConfig cfg;
    cfg.backend=backend;
    auto ids=readScene(cfg,n);
    auto reversed=ids;
    std::ranges::reverse(reversed);
    SimulationStream stream(sdk,d,cfg,{.singleReaders=2});
    const PhysicsInput in{.target=cfg.handStart};
    const auto first=stream.step(in,ids);
    auto old=stream.latest();
    check(first.status==PhysicsCommitStatus::Published&&old&&old->bodies.size()==n,"Missing body states");
    const auto original=stateDigest(*old,ids);
    for(const auto& body:cfg.bodies) {
        auto observed=old->bodyState(body.id);
        auto live=stream.solver().bodyState(body.id);
        check(observed&&live&&observed->position==live->position&&observed->rotation==live->rotation&&
              observed->linearVelocity==live->linearVelocity&&observed->angularVelocity==live->angularVelocity,
              "Requested body came from the wrong lane");
    }
    check(!old->bodyState(noBody)&&old->bodyState(propBody),"Invalid or missing built-in lookup");
    auto invalid=ids;
    invalid[n/2]=noBody;
    bool caught=false;
    try{(void)stream.publish(invalid);}catch(const std::invalid_argument&){caught=true;}
    check(caught&&!stream.stats().failed&&stream.latest()->sequence==first.sequence,
          "Reuse accepted a different request or changed the world");
    auto repeated=ids;
    repeated.push_back(ids.front());
    check(stream.step(in,repeated).status==PhysicsCommitStatus::Published&&
          stream.latest()->bodies.size()==n&&stream.publish(repeated).status==PhysicsCommitStatus::Reused,
          "Duplicate request changed membership");
    repeated.back()=propBody;
    check(stream.publish(repeated).status==PhysicsCommitStatus::Reused,"Explicit built-in request");
    Reader reader(stream);
    const unsigned warmup=8;
    for(unsigned i=0;i<warmup+samples;++i) {
        auto start=Clock::now();
        const auto result=stream.step(in,ids);
        const auto total=us(start);
        const auto m=stream.solver().metrics();
        const auto sample=stream.latest();
        check(result.status==PhysicsCommitStatus::Published&&result.state.tick==3+i&&
              sample->sequence==result.sequence&&sample->bodies.size()==n,
              "Published the wrong step");
        start=Clock::now();
        const auto sum=stateDigest(*sample,reversed);
        const auto query=us(start);
        start=Clock::now();
        const auto reused=stream.publish(ids);
        const auto reuse=us(start);
        reader.wake();
        start=Clock::now();
        const auto raced=stream.publish(reversed);
        const auto concurrent=us(start);
        reader.join(result.sequence);
        for(const auto& commit:{reused,raced})
            check(commit.status==PhysicsCommitStatus::Reused&&commit.sequence==result.sequence&&
                  commit.state.tick==result.state.tick&&commit.slot==result.slot,"Reuse advanced the solver");
        check(sum==stateDigest(*sample,reversed)&&!m.errors&&!m.warnings,"Invalid repeated read or SDK diagnostic");
        if(csv&&i>=warmup)std::fprintf(csv,
            "%s,%u,%u,%llu,%llu,%llu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n",
            backend==PhysicsBackend::Cpu?"cpu":"direct",n,i,result.state.tick,result.sequence,sum,
            total,m.lastSolveMs*1000.,m.lastReadMs*1000.,m.lastStepMs*1000.,
            total-m.lastStepMs*1000.,query,reuse,concurrent,reader.micros);
    }
    const auto stats=stream.stats();
    check(stats.pinned==1&&stats.reused==2*(samples+warmup)+2&&stats.publications==samples+warmup+3&&
          !stats.pressure&&!stats.failed&&stateDigest(*old,ids)==original,"Retained sample overwritten");
    old.reset();
    check(!stream.stats().pinned,"Unreleased reader");
}

} // namespace

int main(int argc,char** argv) try {
    bool validation=false;
    unsigned samples=0;
    const char* file=nullptr;
    for(int i=1;i<argc;++i){
        if(!std::strcmp(argv[i],"--validation"))validation=true;
        else if(!std::strcmp(argv[i],"--csv")&&i+1<argc)file=argv[++i];
        else if(!std::strcmp(argv[i],"--samples")&&i+1<argc)samples=std::stoul(argv[++i]);
        else throw std::invalid_argument("Unknown snapshot workload argument");
    }
    check(samples<=64&&bool(file)==bool(samples),"Use --csv path --samples 1..64 to measure");
    FILE* csv=nullptr;
    if(file) {
        check(fopen_s(&csv,file,"wbx")==0,"Cannot create a new CSV");
        std::fputs("backend,bodies,index,tick,sequence,digest,step_us,solve_us,read_us,physics_us,"
                   "assembly_us,query_us,reuse_us,concurrent_us,reader_us\n",csv);
    }
    {
        TestDevice d;
        d.init(validation);
        PhysicsSdk sdk;
        for(auto mode:{PhysicsBackend::Cpu,PhysicsBackend::VulkanDirect})
            for(unsigned n:{1u,65u,1025u,4097u})
                if(csv||n<4097)exercise(sdk,d.borrowed,mode,n,samples?samples:2,csv);
    }
    if(csv)check(!std::ferror(csv)&&std::fclose(csv)==0,"CSV write failure");
    check(!validationErrors&&!validationWarnings,"Vulkan diagnostics");
    std::puts("PASS snapshot requests");
    return 0;
} catch(const std::exception& e){
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
