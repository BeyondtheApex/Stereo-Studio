// The real synchronous module pair and bus, with no GPU, transport worker
// or wall-clock sleeps. Exercise otherwise narrow admission/teardown races.
#include "DeliveryWorld.hpp"
#include "Allocations.hpp"
#include "runtime/control/Tape.hpp"
#include "runtime/Launch.hpp"
#include "contracts/generated/Native.h"
#include "contracts/generated/OutputsJson.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <chrono>
#include <fstream>

namespace {
using namespace studio;
using namespace studio::control;
using namespace studio::control::test;
using Paths=std::span<const fs::path>;
using Json=nlohmann::json;
constexpr uint32_t boundaryFrames=80;
struct Track {
    size_t count{};
    Track(){allocations=&count;}
    ~Track(){allocations=nullptr;}
};
struct Driver {
    control::test::World world;
    Input input;
    bool paused{};
    int view{};
    Playback player{paused,view,0,false};
    Time nowUs=10000;
    uint32_t id{};
    uint64_t tick{};
    Driver(Paths paths,bool replay):world(paths,replay){}
    Point point()const{return {Time(world.connection),nowUs};}
    Receiver owner() {return {input,player,&world.bus,world.epoch,false,false,true};}
    Reply issue(Command c,Tape* tape){
        c.id=++id;
        const Request request{c,nowUs-10,world.connection};
        return tape?tape->issue(owner(),request,point()):owner().accept(request,point());
    }
    void deliver(uint32_t frame,Tape* tape,Point begin,Point sample){
        if(std::exchange(player.reset,false)){world.reset();tick=0;}
        Inputs value;
        if(tape)sample=tape->sample(sample);
        input.sample(value,uint64_t(sample.connection),world.epoch,sample.clockUs);
        if(tape)begin=tape->begin(begin,world.epoch,tick,frame/60.);
        world.bus.begin(uint64_t(begin.connection),world.epoch,begin.clockUs);
        native::Sample event{{world.db.world(),world.epoch,frame+1},tick,{frame,frame/60.,true}};
        for(auto system:world.runtime.before())world.runtime.invoke(system,event);
        tick+=2;
        event.tick=tick;
        world.runtime.dispatch(event);
        world.bus.complete(frame,tick);
        if(tape)tape->complete(&world.bus,frame,tick);
    }
};

void boundaries(Paths paths,Options opts,bool replay){
    Driver driver(paths,replay);
    auto& w=driver.world;
    Tape tape(opts,paths);
    Tape::validate(w.runtime.catalog());
    tape.bind(&w.bus);
    const auto reserved=tape.reserved();
    for(uint32_t i=0;i<boundaryFrames;++i){
        driver.nowUs+=5000;
        if(i==4){++w.connection;driver.id=0;}
        if(i==6)expect(w.db.destroy(w.runtime.handle(w.runtime.before().front())),"Missing receiving system");
        // Inject disconnection and expiration between owner acceptance and
        // posting. The detached replay supplies its own point each time.
        auto point=driver.point(),begin=point;
        if(i==2)begin.clockUs+=1000;
        if(i==3)begin.connection=0;
        if(!tape.poll(driver.owner())){
            auto send=[&](Command c,Result expected=Result::Queued){
                auto reply=driver.issue(c,&tape);
                expect(reply.result==expected,"Wrong admission result");
            };
            if(!i)for(uint32_t j=0;j<capacity;++j)send(w.send(100+j));
            else if(i==1){
                auto cmd=w.send(6);
                cmd.value->entity=std::array{0u,0xffffffffu};
                send(cmd);
                cmd.sampleUs=driver.nowUs+1;send(cmd,Result::Invalid);
                cmd.sampleUs=driver.nowUs-1000;send(cmd,Result::Expired);
            }else if(i==4){
                send(w.send(13));
                send(Command{.op=Op::Restart});
                send(Command{.op=Op::Restart},Result::Busy);
            }else if(i==5){
                auto cmd=w.send(8);
                cmd.epoch=w.epoch-1;
                send(cmd,Result::Stale);
                cmd.epoch=w.epoch;send(cmd);
            }else if(i==7)send(Command{.op=Op::Restart});
            else if(i!=8)send(w.send(i));
        }
        driver.deliver(i,&tape,replay?Point{}:begin,replay?Point{}:point);
        auto stats=w.stats();
        if(i==0)expect(stats.events==8&&stats.delivered==8&&stats.mutations==1&&stats.publications==1,
                       "Failed to merge one batch without losing events");
        if(i==3)expect(stats.delivered==8&&stats.refused==3&&stats.events==8,"Failed delivery changed the world");
        if(i==4)expect(!stats.publications&&stats.refused==4&&w.epoch==2,"Old command crossed a reset");
        if(i==6)expect(stats.publications==1&&stats.refused==5,"Dead receiver acknowledged input");
        if(i==8)expect(!stats.events&&!stats.publications&&w.epoch==3,"Old command repeated on an empty frame");
        expect(!stats.pending&&tape.reserved()==reserved,"Unbounded journal growth");
    }
    const auto s=w.stats();
    expect(s.publications==boundaryFrames-9&&s.delivered==boundaryFrames&&s.refused==5,
           "Incorrect applied or rejected sequence totals");
    expect(!w.ticket(14,Result::Stale).receipt,"An overwritten ticket was resurrected");
    tape.finish();
}

template<class F> void refuses(F&& f,const char* message){
    try{f();}
    catch(const std::exception& error){
        if(!std::string_view(error.what()).contains(message))throw;
        return;
    }
    throw std::runtime_error("Invalid command tape accepted");
}
void negative(Paths paths,Options opts,const fs::path& device){
    const auto file=opts.commandReplay;
    auto original=Json::parse(std::ifstream(file));
    const auto& r=original["requests"];
    expect(r[8]["delivered"]=="stale"&&r[11]["delivered"]=="expired"&&
           r[12]["delivered"]=="stale"&&r[13]["delivered"]=="stale"&&r[18]["delivered"]=="disabled",
           "Missing post-queue outcomes");
    auto modules=std::array{paths[1],paths[0]};
    refuses([&]{Tape wrong(opts,modules);},"modules");
    opts.commandReplay=file.parent_path()/"broken.json";
    auto reject=[&](const char* error,auto&& edit){
        auto copy=original;
        edit(copy);
        std::ofstream(opts.commandReplay)<<copy;
        refuses([&]{boundaries(paths,opts,true);},error);
    };
    reject("Duplicate",[](auto& j){j["requests"][1]["command"]["id"]=1;});
    reject("range",[](auto& j){j["frames"].back()["requests"]=8;});
    reject("Incomplete",[](auto& j){j["frames"].erase(1);});
    reject("Incomplete",[](auto& j){j["requests"][0].erase("delivered");});
    reject("port schema",[](auto& j){j["context"]["ports"][0]["stride"]=1;});
    reject("ticket",[](auto& j){j["requests"][0]["receipt"]["ticket"]=2;});
    reject("admission result",[](auto& j){j["requests"][9]["result"]="stale";});
    reject("sequence diverged",[](auto& j){j["requests"][0]["receipt"]["sequence"]=2;});
    reject("epoch, tick",[](auto& j){j["frames"][2]["inputTick"]=20;});
    // No openSlot() request is made on this path; no external writer exists.
    native::Runtime source(std::span{&device,1},{},STUDIO_DATA_ID);
    refuses([&]{Tape::validate(source.catalog());},"external device");
    auto declaration=*source.catalog().systems[0].entry;
    declaration.flags=STUDIO_LIVE_ONLY;declaration.count=0;declaration.ports=nullptr;
    std::array<const StudioSystem*,1> entries{&declaration};
    native::Catalog live(entries);
    refuses([&]{Tape::validate(live);},"live-only");
}

enum class Mode {Live,Record,Replay};
constexpr uint32_t window=32;
struct Cost {
    uint64_t nanoseconds{},events{},reserved{},allocations{};
    std::array<uint64_t,64> windows{};
    uint32_t used{};
};
Cost measure(Paths paths,Options opts,const fs::path& file,Mode mode,uint32_t count,bool save){
    Driver driver(paths,mode==Mode::Replay);
    auto& w=driver.world;
    std::optional<Tape> tape;
    if(mode!=Mode::Live){
        if(mode==Mode::Replay)opts.commandReplay=file;
        else opts.commandLog=save?file:file.parent_path()/"unsaved.json";
        tape.emplace(opts,paths);
        tape->bind(&w.bus);
    }
    // Build precisely the same packets for both live arms. The detached arm
    // must obtain them from the journal. All decoding and I/O stay outside.
    std::array<Request,capacity> batch;
    for(uint32_t i=0;i<count;++i)batch[i]={w.send(100+i),driver.nowUs-10,w.connection};
    Cost cost;
    const uint32_t warmup=opts.frames>=4*window?2*window:0;
    {
        Track track;
        for(uint32_t base=0;base<opts.frames;base+=window){
            const auto start=Clock::now();
            for(uint32_t i=base;i<base+window;++i){
                auto receiver=driver.owner();
                receiver.sealed=bool(tape);
                const auto point=driver.point();
                if(!tape||!tape->poll(receiver)){
                    for(auto& row:std::span(batch).first(count)){
                        row.command.id=++driver.id;
                        auto reply=tape?tape->issue(receiver,row,point):receiver.accept(row,point);
                        if(reply.result==Result::Busy&&i>=wire::CommandTake::max_requests/count){
                            expect(!w.stats().pending,"Overflowing requests reached the world");
                            break;
                        }
                        expect(reply.result==Result::Queued,"Benchmark admission failed");
                    }
                }
                driver.deliver(i,tape?&*tape:nullptr,point,point);
            }
            auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
            if(base>=warmup){
                cost.nanoseconds+=ns;
                cost.windows.at(cost.used++)=ns;
            }
        }
        cost.allocations=track.count;
    }
    auto stats=w.stats();
    cost.events=stats.events;
    expect(stats.delivered==uint64_t(opts.frames)*count&&stats.commands==stats.events&&
           stats.events==stats.delivered&&stats.publications==(count?opts.frames:0)&&!stats.refused,
           "Wrong workload or missing receipts");
    if(tape){
        cost.reserved=tape->reserved();
        expect(tape->requests()==stats.events,"Lost recorded command");
        if(save||mode==Mode::Replay)tape->finish();
    }
    expect(!cost.allocations,"Owner made C++ heap allocations");
    return cost;
}
void costs(Paths paths,Options opts,const fs::path& folder,bool full){
    auto out=std::ofstream(folder/"samples.csv");
    out<<"count,round,arm,warmup,frames,ns,events,reserved,allocations,window_ns\n";
    opts.frames=full?2048:128;
    for(auto count:{0u,1u,8u}){
        auto path=folder/(std::to_string(count)+".json");
        measure(paths,opts,path,Mode::Record,count,true);
        // A/A' use the same path. Alternate paired order across all arms.
        constexpr std::array orders{"AaBC","CBaA","BCaA","AaCB","BCaA","AaCB","AaBC","CBaA"};
        for(uint32_t round=0;round<(full?16u:1u);++round){
            for(char arm:std::string_view(orders[round%orders.size()])){
                auto mode=arm=='C'?Mode::Replay:arm=='B'?Mode::Record:Mode::Live;
                auto result=measure(paths,opts,path,mode,count,false);
                out<<count<<','<<round<<','<<arm<<','<<2*window<<','<<opts.frames-2*window<<','
                   <<result.nanoseconds<<','<<result.events<<','<<result.reserved<<','<<result.allocations<<',';
                for(auto ns:std::span(result.windows).first(result.used))out<<ns<<' ';
                out<<'\n';
            }
        }
    }
    out.close();
    expect(!out.fail(),"Cost output failed");
}
void overflow(Paths paths,Options opts,const fs::path& folder){
    opts.frames=2080;
    refuses([&]{measure(paths,opts,folder/"overflow.json",Mode::Record,8,true);},"budget exhausted");
    expect(!fs::exists(folder/"overflow.json"),"A partial take escaped");
}
} // namespace
int wmain(int argc,wchar_t** argv)try{
    expect(argc==6||argc==7,"Expected relay, aggregate, device, program and output directory");
    std::array paths{fs::path(argv[1]),fs::path(argv[2])};
    auto folder=fs::path(argv[5]);
    const bool full=argc==7&&std::wstring_view(argv[6])==L"--cost";
    if(!full)folder/=std::to_string(now());
    expect(fs::create_directories(folder),"Output directory exists");
    Options opts;
    opts.ir=argv[4];opts.frames=boundaryFrames;opts.headless=true;opts.fps=60;
    if(!full){
        auto file=folder/"journal.json";
        auto record=opts;record.commandLog=file;
        auto replay=opts;replay.commandReplay=file;
        boundaries(paths,record,false);
        boundaries(paths,replay,true);
        negative(paths,replay,argv[3]);
        overflow(paths,opts,folder);
    }
    costs(paths,opts,folder,full);
    std::cout<<"Verified receipts, budgets and allocation-free owner cuts\n";
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
