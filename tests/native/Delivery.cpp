// Deterministic delivery boundaries through the same two DLLs as ports.py.
// Control admission and ECS commit happen at different clocks.
#include "DeliveryWorld.hpp"

namespace {
using namespace studio;
using namespace studio::control;
using namespace studio::control::test;
void objects(std::span<const std::filesystem::path> paths){
    entities::Registry db;
    native::Runtime runtime(paths);
    const auto other=db.create("meter","auxiliary");
    bool conflict=false;
    try{auto bad=runtime.stage(db,1,120,false);}catch(const std::invalid_argument&){conflict=true;}
    expect(conflict&&db.size()==1&&db.alive(other),"Partial registration leaked or replaced an entity");
    db.destroy(other);
    {
        auto candidate=runtime.stage(db,1,120,false);
        auto h=db.find("meter","primary");
        expect(db.size()==4&&db.destroy(h),"Missing staged module object");
        auto replacement=db.create("meter","primary");
        bool stale=false;
        try{runtime.activate(std::move(candidate));}catch(const std::invalid_argument&){stale=true;}
        expect(stale&&db.alive(replacement),"Changed object activated a stale binding");
    }
    expect(db.size()==1&&db.destroy(db.find("meter","primary")),"Rollback destroyed the replacement");
    runtime.activate(runtime.stage(db,1,120,false));
    const auto first=db.find("meter","primary");
    expect(db.size()==4&&db.alive(first),"Named module entities did not activate");
    db.revoke();
    runtime.activate(runtime.stage(db,2,120,false));
    auto current=db.find("meter","primary");
    expect(!db.alive(first)&&db.alive(current)&&first.key==current.key&&db.size()==4,
           "New epoch duplicated objects or leaked old addresses");
}

void delivery(std::span<const std::filesystem::path> paths){
    World w(paths);
    w.query(Command{.op=Op::Send},Result::Invalid);
    w.query(Command{.op=Op::Receipt},Result::Invalid);
    w.query(w.send(1),Result::Disabled,true);
    auto cmd=w.send(1);
    cmd.sampleUs=w.nowUs+1;
    w.query(cmd,Result::Invalid);
    cmd.sampleUs=w.nowUs-1000;
    w.query(cmd,Result::Expired);
    cmd.sampleUs.reset();cmd.epoch=2;
    w.query(cmd,Result::Stale);
    expect(!w.stats().pending,"Invalid request took a ticket");

    std::array<Time,capacity> issued{};
    for(uint32_t i=0;i<capacity;++i){
        auto row=w.send(100+i);
        row.sampleUs=w.nowUs-400+i;
        auto queued=w.query(row,Result::Queued);
        issued[i]=queued.receipt.value().ticket;
        expect(!w.ticket(issued[i],Result::Queued).receipt.value().frame,"Premature delivery");
    }
    w.query(w.send(0),Result::Busy);
    expect(w.stats().pending==capacity&&!w.stats().commands,"Queued writes leaked before admission");
    w.nowUs+=300;
    w.advance();
    auto stats=w.stats();
    expect(!stats.pending&&stats.commands==capacity&&stats.events==capacity&&stats.delivered==capacity&&
           stats.mutations==1&&stats.publications==1,"Lost notifications or duplicate state writes");
    for(uint32_t i=0;i<capacity;++i){
        auto receipt=w.ticket(issued[i],Result::Applied).receipt.value();
        expect(receipt.port==w.command&&receipt.sequence==i+1&&receipt.frame==w.frame&&receipt.tick==2*w.frame,
               "Missing individual receipt or incorrect consuming boundary");
    }
    Command read{.op=Op::Port};
    read.port=w.output;read.epoch=Time(w.epoch);read.row=0;
    auto data=w.query(read,Result::Snapshot).port.value();
    auto words=data.value.value().words;
    expect(data.timeUs==9600+capacity-1&&words[0]==1&&words[1]==100+capacity-1&&
           words[2]==1&&words[3]==capacity,"Wrong time, state, change count or event total");
    auto outputs=w.runtime.sources();
    expect(outputs.size()==1&&outputs[0].name=="meters.total"&&outputs[0].stride==16&&outputs[0].capacity==1,
           "CPU producer metadata is incomplete");
    constexpr std::array selection{0u};
    auto records=w.runtime.capture(selection,w.db.world(),w.epoch,w.frame);
    auto row=records.views.front();
    expect(row.version==resources::Version{w.db.world(),w.epoch,1}&&row.timestampNs==int64_t(data.timeUs)*1000&&
           row.data.size()==16&&!std::memcmp(row.data.data(),words.data(),16),"IPC and GPU input disagree");
    auto component=w.runtime.exchange().read(w.runtime.catalog().find("meters.level"));
    expect(component.count==1&&component.entities[0]==w.db.find("meter","primary"),
           "State attached to a system instead of a module object");
    w.advance();
    expect(w.stats().publications==1,"Redelivered an earlier event");

    auto expired=w.query(w.send(3),Result::Queued).receipt.value().ticket;
    w.nowUs+=1000;w.advance();
    w.ticket(expired,Result::Expired);
    auto stale=w.query(w.send(4),Result::Queued).receipt.value().ticket;
    ++w.connection;w.advance();
    expect(!w.ticket(stale,Result::Stale).receipt,"Disclosed a previous connection's ticket");
    auto old=w.query(w.send(5),Result::Queued).receipt.value().ticket;
    w.reset();w.advance();
    bool staleInput=false;
    try{(void)w.runtime.capture(selection,records.world,records.generation,w.frame);}
    catch(const std::invalid_argument&){staleInput=true;}
    expect(staleInput,"Old resource producer survived activation");
    auto fresh=w.runtime.capture(selection,w.db.world(),w.epoch,w.frame);
    expect(fresh.views.size()==1&&!fresh.views.front().version&&fresh.views.front().data.empty(),
           "Reset retained published records");
    expect(!w.ticket(old,Result::Stale).receipt&&!w.stats().commands&&w.stats().refused==3,
           "Queued request crossed world activation");

    for(uint32_t i=0;i<65;++i){
        auto next=w.query(w.send(i),Result::Queued).receipt.value().ticket;
        if(!i)old=next;
        w.advance();w.ticket(next,Result::Applied);
    }
    expect(!w.ticket(old,Result::Stale).receipt,"Wrapped ticket alias");
    auto disabled=w.query(w.send(6),Result::Queued).receipt.value().ticket;
    expect(w.db.destroy(w.runtime.handle(w.runtime.before().front())),"Missing command receiver");
    w.advance();
    auto result=w.ticket(disabled,Result::Disabled).receipt.value();
    expect(!result.frame&&!result.tick&&w.stats().refused==4&&w.stats().publications==65,
           "Missing receiver acknowledged a command");
    expect(!w.runtime.finish().failed,"Failed system");
}
}
int main(int argc,char** argv)try{
    expect(argc==3,"Expected relay and aggregate paths");
    std::array paths{std::filesystem::path(argv[1]),std::filesystem::path(argv[2])};
    objects(paths);delivery(paths);
    std::swap(paths[0],paths[1]);objects(paths);delivery(paths);
    std::cout<<"Verified both DLL orders, queue limits, owner commit, expiry, disconnect, reload and ticket reuse\n";
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
