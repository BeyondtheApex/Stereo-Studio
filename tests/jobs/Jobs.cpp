#include "runtime/Jobs.hpp"
#include "runtime/jobs/Schedule.hpp"
#include <array>
#include <chrono>
#include <future>
#include <iostream>
#include <numeric>

using namespace studio;
namespace {
using namespace std::chrono_literals;
void check(bool valid,std::string_view reason) {
    if(!valid)throw std::runtime_error(std::string(reason));
}
template<class F> void reject(F&& f,std::string_view part) {
    try{f();}
    catch(const std::exception& e) {
        check(std::string_view(e.what()).find(part)!=std::string_view::npos,e.what());
        return;
    }
    throw std::runtime_error("Expected failure: "+std::string(part));
}
void validation() {
    using jobs::Affinity;
    reject([]{Jobs::Plan p;p.seal();},"empty");
    reject([]{Jobs::Plan p;p.add("x");p.add("x");p.seal();},"duplicate");
    reject([]{Jobs::Plan p;p.add("a",{4});p.seal();},"unknown");
    reject([]{Jobs::Plan p;p.add("a");p.add("b",{0,0});p.seal();},"duplicate");
    reject([]{Jobs::Plan p;p.add("a",{0});p.seal();},"cycle");
    reject([]{Jobs::Plan p;auto a=p.add("a");auto b=p.add("b",{a});p.depends(a,b);p.seal();},"cycle");
    for(bool read:{false,true})reject([&]{
        Jobs::Plan p;
        p.add("a",{},Affinity::Any,{jobs::write("pose")});
        p.add("b",{},Affinity::Owner,{read?jobs::read("pose"):jobs::write("pose")});
        p.seal();
    },"pose");
    Jobs::Plan p;
    const auto a=p.add("a",{},Affinity::Any,{jobs::read("asset")});
    const auto b=p.add("b",{},Affinity::Any,{jobs::read("asset")});
    const auto sink=p.add("sink",{},Affinity::Any,{jobs::write("asset")});
    auto link=p.add("barrier",{a,b});
    p.depends(sink,link);
    p.seal();
    check(p.order().back()==sink,"forward dependency");
    {
        Jobs::Plan declared;
        const auto clear=declared.add("clear");
        const auto transform=declared.add("transform",{clear});
        const auto publish=declared.add("publish");
        declared.seal();
        check(std::ranges::equal(declared.order(),std::array{clear,transform,publish}),
              "Explicit predecessor moved a ready producer after its consumer");
    }
    reject([&]{p.add("late");},"sealed");
    Jobs jobs(0);
    auto fn=[]{};
    auto range=[](uint32_t,uint32_t,uint32_t){};
    reject([&]{Jobs::range(1,0,range);},"grain");
    std::array calls{Jobs::task(fn)};
    reject([&]{jobs.run(p,calls);},"bindings");
    Jobs::Plan q;
    q.add("pending");
    reject([&]{jobs.run(q,calls);},"sealed");
}

// Demonstrate a third backend which neither knows nor creates an enki task.
struct ReverseRanges final : jobs::Executor {
    uint32_t workers() const noexcept override {return 0;}
    std::string_view name() const noexcept override {return "reverse";}
    void dispatch(jobs::Run& run) override {
        for(auto id:run.plan().order())
            for(auto n=run.call(id).size();n;--n)run.execute(id,n-1,n,0);
    }
};

void replacement() {
    Jobs jobs(std::make_unique<ReverseRanges>());
    Jobs::Plan plan;auto a=plan.add("source");plan.add("finish",{a});plan.seal();
    std::string order;
    auto f=[&](uint32_t a,uint32_t b,uint32_t){for(;a<b;++a)order+=char('a'+a);};
    auto g=[&]{order+='.';};
    std::array calls{Jobs::range(4,1,f),Jobs::task(g)};
    jobs.run(plan,calls);
    jobs.run(plan,calls,Jobs::Mode::Serial);
    check(order=="dcba.abcd.","replacement backend and serial reference");
}

void isolation() {
    Jobs owner(0);
    Jobs::Plan p;p.add("root");p.seal();
    auto empty=[]{};
    std::array calls{Jobs::task(empty)};
    auto nested=[&]{
        reject([&]{owner.run(p,calls);},"Nested");
        auto rival=std::async(std::launch::async,[&]{
            reject([&]{owner.run(p,calls);},"foreign");
            Jobs other(0);
            reject([&]{other.run(p,calls);},"already running");
        });
        rival.get();
    };
    owner.run(p,std::array{Jobs::task(nested)});
    owner.run(p,calls);
}

void runFrame(Jobs& pool,int repetitions,uint64_t& workers) {
    struct Frame {
        const std::thread::id owner;
        uint32_t n,maxWorker;
        int iteration,display{},physics{},lead{},total{};
        std::array<int,137> role{};
        void prepare(){display=iteration+1;}
        void solve(){physics=iteration+2;}
        jobs::Extent extent()const{return {n,uint32_t(iteration%7+1)};}
        void extras(uint32_t a,uint32_t b,uint32_t worker) {
            check(a<b&&b<=n&&worker<=maxWorker,"range partition");
            for(;a<b;++a)role[a]=int(a+1);
        }
        void hero(){lead=display+physics;}
        void combine(){
            check(owner==std::this_thread::get_id(),"combine owner affinity");
            total=std::accumulate(role.begin(),role.end(),lead);
        }
        void validate(){
            check(owner==std::this_thread::get_id(),"validation owner affinity");
            check(total==iteration*2+3+int(n*(n+1)/2),"unpublished predecessor");
        }
    };
    jobs::Schedule<Frame> graph;
    graph.task<&Frame::prepare>({"prepare",{},{"display"}});
    graph.task<&Frame::solve>({"step",{},{"world"}});
    graph.range<&Frame::extras,&Frame::extent>({"extras",{},{"roles"}});
    graph.task<&Frame::hero>({"pose",{"display","world"},{"lead"}});
    graph.task<&Frame::combine>({"combine",{"roles","lead"},{"total"},{},Jobs::Affinity::Owner});
    graph.task<&Frame::validate>({"check",{"total"},{},{},Jobs::Affinity::Owner});
    graph.compile();
    jobs::FrameProfile profile;
    for(int iteration=0;iteration<repetitions;++iteration) {
        Frame frame{std::this_thread::get_id(),(iteration*73u)%137u,pool.count(),iteration};
        auto mode=iteration%13==1?Jobs::Mode::Serial:Jobs::Mode::Automatic;
        graph.dispatch(pool,frame,mode,&profile);
        check(profile.dispatch>=profile.nodes.back().end,"profile dispatch bound");
        for(auto& t:profile.nodes) {
            check(t.ready<=t.start&&t.start<=t.end&&t.busy>=0&&t.partitions,"timing bounds");
            check(t.outcome==jobs::Outcome::Succeeded,"unexpected failure");
            if(mode==Jobs::Mode::Serial)check(t.workers==1,"serial execution");
            workers|=t.workers;
        }
    }
}

void faults(Jobs& pool) {
    Jobs::Plan p;
    auto root=p.add("root",{},Jobs::Affinity::Owner);
    auto a=p.add("first",{root});
    auto b=p.add("second",{root});
    auto c=p.add("skipped",{a,b});
    p.add("grandchild",{c},Jobs::Affinity::Owner);
    p.add("unrelated");
    p.seal();
    auto owner=std::this_thread::get_id();
    int ran=0,other=0;bool fail=true;
    auto begin=[&]{check(std::this_thread::get_id()==owner,"pinned root");};
    auto first=[&](uint32_t,uint32_t,uint32_t){if(fail)throw std::runtime_error("first");};
    auto second=[&]{if(fail)throw std::runtime_error("second");};
    auto after=[&]{++ran;};
    auto indep=[&]{++other;};
    std::array calls{Jobs::task(begin),Jobs::range(513,7,first),Jobs::task(second),
        Jobs::task(after),Jobs::task(after),Jobs::task(indep)};
    std::array<Jobs::Timing,6> timings;
    for(int i=0;i<40;++i) {
        fail=true;
        reject([&]{pool.run(p,calls,Jobs::Mode::Automatic,timings);},"first");
        check(timings[1].outcome==jobs::Outcome::Failed&&timings[2].outcome==jobs::Outcome::Failed,
            "both root failures");
        check(timings[3].outcome==jobs::Outcome::Skipped&&timings[4].outcome==jobs::Outcome::Skipped,
            "transitive dependency failure");
        check(other==i*2+1&&ran==i*2,"quarantine only descendants");
        fail=false;pool.run(p,calls);
        check(other==(i+1)*2&&ran==(i+1)*2,"rebind after failure");
    }
    Jobs::Plan batch;
    const auto items=batch.add("range");
    batch.add("consume",{items});
    batch.seal();
    int consumed=0;
    auto failRange=[](auto...){throw std::runtime_error("range failure");};
    auto consume=[&]{++consumed;};
    pool.run(batch,std::array{Jobs::range(0,1,failRange),Jobs::task(consume)});
    check(consumed==1,"empty range did not release dependent");
    reject([&]{pool.run(batch,std::array{Jobs::range(500,1,failRange),Jobs::task(consume)});},"range failure");
    check(consumed==1,"failed range reached consumer");
}
template<class F> void until(F complete) {
    const auto limit=std::chrono::steady_clock::now()+5s;
    while(!complete()) {
        if(std::chrono::steady_clock::now()>limit)throw std::runtime_error("background timeout");
        std::this_thread::yield();
    }
}
void background() {
    Jobs serial(0);
    auto immediate=serial.trySubmit(8,[](std::stop_token){return std::make_unique<int>(92);});
    check(immediate&&immediate->ready()&&*immediate->take(8)==92,"serial background fallback");
    reject([&]{(void)immediate->take(8);},"unavailable");
    auto cancelled=serial.trySubmit(8,[](std::stop_token){return 4;});
    check(cancelled->ready()&&cancelled->cancel(),"late receiver cancellation");
    reject([&]{(void)cancelled->take(8);},"cancelled");
    reject([&]{(void)cancelled->take(8);},"unavailable");
    auto old=serial.trySubmit(8,[](std::stop_token){return 3;});
    reject([&]{(void)old->take(9);},"generation");
    auto failed=serial.trySubmit(8,[](std::stop_token){throw std::runtime_error("worker fault");});
    reject([&]{failed->take(8);},"worker fault");
    std::optional<jobs::Ticket<void>> abandoned;
    {
        Jobs pool(1);
        std::atomic<bool> started{},returned{};
        auto held=pool.trySubmit(3,[&](std::stop_token stop) {
            started=true;
            until([&]{return stop.stop_requested();});
            returned=true;
        });
        until([&]{return started.load();});
        auto data=std::make_unique<int>(23);
        auto pending=[v=std::move(data)](std::stop_token){return *v;};
        check(!pool.trySubmit(4,std::move(pending)),"unbounded background admission");
        reject([&]{held->take(3);},"unavailable");
        // The only background worker is occupied. The owner must still
        // service all foreground branches and both pinned continuations.
        uint64_t workers=0;
        runFrame(pool,8,workers);
        check(workers==1,"worker was not held");
        held->cancel();
        held->waitOnShutdown();
        check(held->ready()&&returned.load(),"borrowed owner destroyed before cancellation completed");
        reject([&]{held->take(3);},"cancelled");
        held->waitOnShutdown(); // a consumed result no longer owns any work
        std::optional<jobs::Ticket<int>> accepted;
        until([&]{accepted=pool.trySubmit(4,std::move(pending));return bool(accepted);});
        until([&]{return accepted->ready();});
        check(accepted->take(4)==23,"retry consumed rejected callback");
        until([&]{
            abandoned=pool.trySubmit(4,[](std::stop_token stop) {
                until([&]{return stop.stop_requested();});
            });
            return bool(abandoned);
        });
    }
    check(abandoned->ready(),"shutdown did not drain background work");
    reject([&]{abandoned->take(4);},"cancelled");
}
void overlap(Jobs& pool) {
    if(pool.count()<2)return;
    // A depends only on B. Waiting for C before A would deadlock this test.
    Jobs::Plan p;
    auto b=p.add("b");
    p.add("c");
    p.add("a",{b});
    p.seal();
    std::atomic<bool> done{};
    std::promise<void> released;
    auto ready=released.get_future();
    auto src=[]{};
    auto wait=[&]{check(ready.wait_for(3s)==std::future_status::ready,"unrelated barrier");};
    auto dependent=[&]{released.set_value();done=true;};
    std::array calls{Jobs::task(src),Jobs::task(wait),Jobs::task(dependent)};
    pool.run(p,calls);
    check(done,"incomplete dependencies");
    // Force two CPU participants. A caller-only implementation times out.
    std::atomic<int> entered{};
    const auto owner=std::this_thread::get_id();
    std::atomic<bool> worker{};
    auto task=[&](uint32_t,uint32_t,uint32_t) {
        if(owner!=std::this_thread::get_id())worker=true;
        auto until=std::chrono::steady_clock::now()+3s;
        ++entered;
        while(entered<2) {
            if(std::chrono::steady_clock::now()>until)throw std::runtime_error("no overlap");
            std::this_thread::yield();
        }
    };
    auto second=[&]{task(0,1,0);};
    Jobs::Plan participants;
    participants.add("batch");participants.add("peer");participants.seal();
    pool.run(participants,std::array{Jobs::range(1,1,task),Jobs::task(second)});
    check(entered==2&&worker,"two CPU participants");
}
} // namespace
int main(int argc,char** argv)try {
    int repeat=argc==2?std::stoi(argv[1]):1000;
    validation();replacement();isolation();background();
    for(int workers:{0,1,4}) {
        Jobs pool(workers);
        uint64_t mask=0;
        runFrame(pool,repeat,mask);
        faults(pool);overlap(pool);
        std::cout<<"executor="<<pool.backend()<<" workers="<<pool.count()
                 <<" seen="<<mask<<" frames="<<repeat<<" PASS\n";
    }
}catch(const std::exception& ex){std::cerr<<ex.what()<<'\n';return 1;}
