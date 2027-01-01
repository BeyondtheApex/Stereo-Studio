#include "runtime/Jobs.hpp"
#include "runtime/jobs/Schedule.hpp"
#include <array>
#include <iostream>
#include <numeric>

using namespace studio;
namespace {
void check(bool ok,std::string_view message) {
    if(!ok)throw std::runtime_error(std::string(message));
}
template<class F> void reject(F&& fn,std::string_view reason) {
    try{fn();}
    catch(const std::exception& e) {
        check(std::string_view(e.what()).contains(reason),e.what());
        return;
    }
    throw std::runtime_error("Accepted "+std::string(reason));
}

struct Sample {
    const std::thread::id owner=std::this_thread::get_id();
    uint32_t key{},bias{},stride{1},source{},size{},version{},sum{},other{};
    std::array<uint32_t,137> poses{};
    void publish() {
        if(!key)throw std::runtime_error("publisher failed");
        source=key*3;
        version=key;
    }
    void input(){bias=key+7;}
    jobs::Extent extent()const{return {size,stride};}
    void transform(uint32_t a,uint32_t b,uint32_t) {
        check(a<b&&b<=size&&source==key*3&&version==key,"early transform");
        for(;a<b;++a)poses[a]=source+bias+a;
    }
    void present(){
        check(owner==std::this_thread::get_id(),"owner violation");
        sum=std::accumulate(poses.begin(),poses.end(),0u);
    }
    void observe(){++other;}
};
using Schedule=jobs::Schedule<Sample>;
using jobs::read;
using jobs::write;
void source(Schedule& s) {
    s.task<&Sample::publish>({"physics",{},{"raw","version"},{write("state")}});
}
void transform(Schedule& s) {
    s.range<&Sample::transform,&Sample::extent>({"retarget",{"version","raw"},{"poses"},
        {read("state"),write("buffer")},jobs::Affinity::Any,{"bias"}});
}
void display(Schedule& s) {
    s.task<&Sample::present>({"camera",{"poses"},{},{read("buffer")},jobs::Affinity::Owner});
}
void graphValidation(){
    auto invalid=[](std::initializer_list<jobs::Task> tasks,std::string_view reason) {
        reject([&]{
            Schedule schedule;
            for(const auto& desc:tasks)schedule.task<&Sample::observe>(desc);
            schedule.compile();
        },reason);
    };
    invalid({},"empty");
    invalid({{"read",{"gone"}}},"Missing producer");
    invalid({{"a",{},{"x"}},{"b",{},{"x"}}},"Duplicate producer");
    invalid({{"a",{},{"x","x"}}},"Duplicate producer");
    invalid({{"a",{},{"x"}},{"b",{"x","x"}}},"duplicate input");
    invalid({{"a",{},{"x"}},{"b",{"x"},{},{},jobs::Affinity::Any,{"x"}}},"duplicate input");
    invalid({{"a",{},{"x"}},{"a",{"x"}}},"duplicate node");
    invalid({{"x",{},{""}}},"Empty output");
    invalid({{"x",{""}}},"Invalid");
    invalid({{"a",{"other"},{"x"}},{"b",{"x"},{"other"}}},"cycle");
    invalid({{"a",{"x"},{"x"}}},"cycle");
    invalid({{"a",{},{"first"},{write("shared")}},{"b",{},{"second"},{read("shared")}}},"Unordered");
    invalid({{"a",{},{"first"},{write("shared")}},{"b",{},{"second"},{write("shared")}}},"Unordered");

    Schedule s;
    display(s);
    reject([&]{s.compile();},"Missing producer");
    reject([&]{s.plan();},"compilation");
    source(s);transform(s);s.compile();
    reject([&]{s.compile();},"already");
    reject([&]{source(s);},"already");
}

void exercise(Jobs& pool,bool extra,bool reverse) {
    Schedule s;
    if(reverse){display(s);transform(s);source(s);}
    else{source(s);transform(s);display(s);}
    const auto unrelated=s.task<&Sample::observe>({"independent"});
    if(extra)s.task<&Sample::input>({"control",{},{"bias"}});
    s.compile();
    const auto nodes=s.plan().nodes();
    check(nodes[1].after.size()==(extra?2u:1u),"wrong parent count");
    check(nodes[1].after[0]==(reverse?2u:0u),"declaration order affected value");
    std::vector<jobs::Timing> times(nodes.size());
    Sample bad;
    bad.stride=0;
    reject([&]{s.run(pool,bad);},"grain");
    bad.stride=1;
    reject([&]{s.run(pool,bad,Jobs::Mode::Automatic,times);},"publisher failed");
    check(bad.other==1&&times[unrelated].outcome==jobs::Outcome::Succeeded,"dropped independent work");
    check(times[reverse?2:0].outcome==jobs::Outcome::Failed&&times[1].outcome==jobs::Outcome::Skipped&&
        times[reverse?0:2].outcome==jobs::Outcome::Skipped,"cross-system error not propagated");

    for(uint32_t i=0;i<512;++i) {
        Sample f;
        f.key=i+1;
        f.stride=i%7+1;
        f.size=(i*73u)%uint32_t(f.poses.size());
        const auto mode=i%13?Jobs::Mode::Automatic:Jobs::Mode::Serial;
        s.run(pool,f,mode,times);
        const auto n=f.size;
        check(f.sum==n*(3*f.key+(extra?f.key+7:0))+(n?n*(n-1)/2:0)&&f.other==1,"bad publication");
        for(auto& t:times) {
            check(t.ready<=t.start&&t.start<=t.end&&t.busy>=0&&t.partitions,"timing bounds");
            check(t.outcome==jobs::Outcome::Succeeded,"unexpected failure");
            if(mode==Jobs::Mode::Serial)check(t.workers==1,"serial execution");
        }
    }
}

void affinity() {
    struct Input{
        uint32_t visits{};
        std::thread::id owner=std::this_thread::get_id();
        void record(){
            check(owner==std::this_thread::get_id(),"owner task escaped");
            ++visits;
        }
    };
    Jobs pool(2);
    for(bool producer:{false,true}){
        jobs::Schedule<Input> graph;
        graph.task<&Input::record>({"record",{},{},{},jobs::Affinity::Owner,{"ready"}});
        if(producer)graph.task<[](Input& i){++i.visits;}>({"prepare",{},{"ready"}});
        graph.compile();
        Input input;
        jobs::FrameProfile cost;
        graph.dispatch(pool,input,Jobs::Mode::Automatic,&cost);
        check(cost.parallel==producer&&cost.nodes[0].workers==1,"unexpected worker admission");
        check(input.visits==1u+producer,"missing task");
        graph.dispatch(pool,input,Jobs::Mode::Serial,&cost);
        check(!cost.parallel&&input.visits==2u*(1u+producer),"serial reference changed");
    }
}
void instances() {
    struct Set {
        std::array<uint32_t,129> values{};
        uint32_t base{};
        void set(uint32_t key){values.at(key)=base+key;}
        void increment(uint32_t key){values.at(key)++;}
    };
    jobs::Schedule<Set> graph;
    for(uint32_t i=0;i<129;++i){
        const auto label=std::to_string(i);
        graph.task<&Set::increment>({"read."+label,{"value."+label}},i);
        graph.task<&Set::set>({"write."+label,{},{"value."+label}},i);
    }
    graph.compile();
    reject([&]{graph.task<&Set::set>({"late"},2);},"already compiled");
    Jobs pool(3);
    for(uint32_t cycle=0;cycle<16;++cycle){
        Set ctx;
        ctx.base=cycle*1000;
        graph.run(pool,ctx,cycle%2?Jobs::Mode::Automatic:Jobs::Mode::Serial);
        for(uint32_t i=0;i<ctx.values.size();++i)check(ctx.values[i]==ctx.base+i+1,"stale instance selector");
    }
}
void isolation() {
    struct Frame { jobs::Schedule<Frame>* graph;Jobs* jobs;bool entered{}; };
    jobs::Schedule<Frame> s;
    s.task<[](Frame& f){
        Frame alias{f.graph,f.jobs};
        reject([&]{f.graph->run(*f.jobs,alias);},"already running");
        check(!alias.entered,"changed borrowed frame");
        f.entered=true;
    }>({"nested"});
    s.compile();
    Jobs serial(0);
    Frame ctx{&s,&serial};
    s.run(serial,ctx);
    check(ctx.entered,"lost dispatch context");
}
} // namespace

int main()try {
    graphValidation();
    affinity();
    instances();
    isolation();
    for(int workers:{0,1,4}) {
        Jobs pool(workers);
        for(bool extra:{false,true})for(bool reverse:{false,true})exercise(pool,extra,reverse);
        std::cout<<"workers="<<workers<<" registrations=4 frames=2048 PASS\n";
    }
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
