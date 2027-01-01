#include "Tape.hpp"
#include "../Launch.hpp"
#include "../native/Runtime.hpp"
#include "assets/Inputs.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "core/Document.hpp"
#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace studio::control {
namespace {
// Admission budgets for the two bounded vectors in CommandTake. One complete
// take may be shorter, never an unmarked prefix of a successful session.
constexpr size_t maxFrames=wire::CommandTake::max_frames,maxRequests=wire::CommandTake::max_requests;
constexpr size_t maxBytes=32*1024*1024;
static_assert(std::is_trivially_copyable_v<wire::CommandFrame>);
static_assert(std::is_trivially_copyable_v<wire::RecordedCommand>);
void require(bool ok,const char* what){
    if(!ok)throw std::invalid_argument(what);
}
bool changes(Op op)noexcept{
    switch(op){
    case Op::Status:case Op::Source:case Op::Receipt:case Op::Port:
    case Op::Subscribe:case Op::Unsubscribe:return false;
    default:return true;
    }
}
std::string fingerprint(const assets::Inputs& source){
    const auto& hash=source.files().front().content;
    constexpr char hex[]="0123456789abcdef";
    std::string text;
    text.reserve(hash.size()*2);
    for(auto b:hash){text+=hex[b>>4];text+=hex[b&15];}
    return text;
}
wire::CommandProgram identify(const fs::path& file,size_t limit){
    assets::Inputs source;
    source.read(file,limit);
    return {fingerprint(source)};
}
struct TapeLimits : core::DocumentLimits {
    static constexpr size_t levels=10;
    static constexpr auto tooDeep="Command tape too deep";
    static constexpr auto duplicate="Duplicate command tape field";
};
wire::CommandTake read(const fs::path& file,std::string_view expected){
    assets::Inputs source;
    auto bytes=source.read(file,maxBytes);
    require(expected.empty()||fingerprint(source)==expected,"Command tape digest mismatch");
    return core::Document::decode<wire::CommandTake,TapeLimits>(bytes);
}
} // namespace

Reply Receiver::accept(const Request& request,Point point)const noexcept{
    Reply reply{};
    reply.id=request.command.id;
    reply.clockUs=point.clockUs;
    reply.epoch=Time(epoch);
    reply.result=sealed&&request.command.op==Op::Reload?Result::Disabled:
        input.accept(request,uint64_t(point.connection),epoch,point.clockUs,readOnly,playback,&reply,recorded);
    if(request.command.op==Op::Send&&reply.result==Result::Snapshot)
        reply.result=bus?bus->request(request,reply,readOnly||recorded):Result::Disabled;
    return reply;
}

void Tape::validate(const native::Catalog& catalog){
    for(const auto& stream:catalog.streams)
        require(!stream.type->device,"Command tapes cannot reproduce external device memory");
    for(const auto& system:catalog.systems)
        require(!(system.entry->flags&STUDIO_LIVE_ONLY),"Command tapes cannot reproduce live-only systems");
}

Tape::Tape(const Options& o,std::span<const fs::path> modules,std::string_view expectedDigest)
    :output(o.commandLog){
    require(o.commands()&&o.frames&&o.frames<=maxFrames&&!o.realtimeClock(),
            "Command tapes require a fixed simulation within the command frame budget");
    require(modules.size()<=wire::CommandContext::max_modules,"Too many native command modules");
    wire::CommandContext context;
    context.program=identify(o.ir,Program::maxSourceBytes);
    for(const auto& file:modules)context.modules.push_back(identify(file,256*1024*1024));
    contract::clockFields([&](auto,auto,auto,auto,auto,auto source,auto dest){
        context.clock.*dest=o.*source;
    });
    context.frames=o.frames;context.paused=o.paused;context.loop=o.loop;context.noCapture=o.noCapture;
    context.style=wire::RuntimeStyle(o.style);context.view=wire::RuntimeView(o.view);
    context.cpu=o.cpu;context.pad=o.pad;context.fluid=o.fluid;context.hostState=o.hostState;
    context.interpolate=o.interpolatePhysics;
    // Path spelling can change on relocation. Which shutters fire cannot.
    if(!o.photos.empty()||o.depth||o.photoEvery||o.photoHz||o.photoWarmup||o.eventSources){
        auto& shutter=context.shutter.emplace();
        shutter.files=!o.photos.empty();shutter.depth=o.depth;
        shutter.photoEvery=o.photoEvery;shutter.photoHz=o.photoHz;shutter.photoWarmup=o.photoWarmup;
        if(o.eventSources){
            shutter.events=*o.eventSources;
            std::ranges::sort(shutter.events->sources,{},&wire::LaunchEvent::name);
        }
    }
    context.width=o.extent.width;context.height=o.extent.height;
    context.shadow=o.shadow;context.samples=o.samples;context.ipd=o.ipd;context.proxy=o.drawProxy;
    if(replay()){
        take=read(o.commandReplay,expectedDigest);
        context.ports=take.context.ports; // validated against the compiled catalog in bind()
        require(context==take.context,"Command tape project, modules, clocks or playback options differ");
        verify();
    }else{
        require(!fs::exists(output),"Command tape output already exists");
        if(output.has_parent_path())fs::create_directories(output.parent_path());
        take.context=std::move(context);
        const auto frames=std::min(maxFrames,size_t(o.frames)*(o.loop?2:1));
        take.frames.reserve(frames);
        take.requests.reserve(std::min(maxRequests,frames*capacity));
    }
}
void Tape::bind(const Bus* bus){
    auto ports=bus?bus->ports():std::span<const wire::RuntimePort>{};
    require(ports.size()<=wire::CommandContext::max_ports,"Too many exposed command ports");
    if(replay())require(std::ranges::equal(ports,take.context.ports),"Command tape port schema differs");
    else take.context.ports.assign(ports.begin(),ports.end());
}

void Tape::verify()const{
    const auto& frames=take.frames;
    require(frames.size()>=take.context.frames&&(take.context.loop||frames.size()==take.context.frames),
            "Incomplete command tape");
    size_t offset=0;
    Time connection{},clock{},ticket{},epoch=1;
    uint32_t lastId{};
    auto cut=[&](Point point){
        require(point.clockUs>=clock,"Regressing command clock");
        clock=point.clockUs;
    };
    for(size_t i=0;i<frames.size();++i){
        const auto& f=frames[i];
        require(f.frame==i&&f.epoch==epoch&&f.generation>=f.epoch&&
                f.requests<=capacity&&f.requests<=take.requests.size()-offset,
                "Invalid command frame, generation or request range");
        for(size_t j=0;j<f.requests;++j){
            const auto& row=take.requests[offset++];
            const auto& c=row.command;
            require(row.connection>0&&row.connection>=connection&&
                    (row.connection!=connection||c.id>lastId),"Duplicate or reordered command");
            connection=row.connection;lastId=c.id;
            cut(row.admitted);
            require(changes(c.op)&&validArguments(c)&&row.receivedUs<=row.admitted.clockUs,
                    "Invalid recorded command or admission time");
            const bool sent=c.op==Op::Send&&row.result==Result::Queued;
            require(sent==row.receipt.has_value()&&sent==row.delivered.has_value(),
                    "Incomplete command delivery");
            if(!sent)continue;
            const auto& r=*row.receipt;
            require(r.ticket==++ticket&&r.port==c.port&&c.epoch==f.epoch,
                    "Command ticket or destination mismatch");
            if(*row.delivered==Result::Applied)
                require(f.epoch==f.generation&&r.sequence&&*r.sequence>0&&r.frame==f.frame&&r.tick==f.tick,
                        "Invalid command application boundary");
            else require(!r.frame&&!r.tick&&(*row.delivered==Result::Stale||*row.delivered==Result::Expired||
                         *row.delivered==Result::Busy||*row.delivered==Result::Disabled),
                         "Invalid rejected command receipt");
        }
        if(f.sample)cut(*f.sample);
        cut(f.delivery);
        epoch=f.generation;
    }
    require(offset==take.requests.size(),"Unreferenced command requests");
}

wire::CommandFrame& Tape::current(){
    require(open,"No active command frame");
    return take.frames[cursor];
}
bool Tape::poll(const Receiver& receiver){
    require(!open,"Repeated command admission");
    sampled=begun=full=false;
    if(!replay()){
        require(cursor<maxFrames&&cursor<take.frames.capacity(),"Command frame budget exhausted");
        auto& f=take.frames.emplace_back();
        f.frame=uint32_t(cursor);f.epoch=Time(receiver.epoch);
        open=true;
        return false;
    }
    require(cursor<take.frames.size(),"Command frames exhausted");
    open=true;
    const auto& f=current();
    require(f.epoch==Time(receiver.epoch),"Command admission generation diverged");
    for(size_t i=0;i<f.requests;++i){
        const auto& row=take.requests[first+i];
        const auto reply=receiver.accept({row.command,row.receivedUs,uint64_t(row.connection)},row.admitted);
        require(reply.result==row.result&&reply.accepted==row.accepted&&
                reply.receipt.has_value()==row.receipt.has_value()&&
                (!reply.receipt||(reply.receipt->ticket==row.receipt->ticket&&reply.receipt->port==row.receipt->port)),
                "Command admission result diverged");
    }
    return true;
}
Reply Tape::issue(const Receiver& owner,const Request& request,Point point)noexcept{
    if(!changes(request.command.op))return owner.accept(request,point);
    if(!open||replay()||take.requests.size()>=maxRequests||take.requests.size()==take.requests.capacity()||
       take.frames[cursor].requests==capacity){
        full=true;
        return {.id=request.command.id,.result=Result::Busy,.clockUs=point.clockUs,.epoch=Time(owner.epoch)};
    }
    auto reply=owner.accept(request,point);
    auto& row=take.requests.emplace_back();
    row.connection=Time(request.connection);row.receivedUs=request.receivedUs;row.admitted=point;
    row.command=request.command;row.result=reply.result;row.accepted=reply.accepted;row.receipt=reply.receipt;
    ++take.frames[cursor].requests;
    return reply;
}
Point Tape::sample(Point point){
    auto& f=current();
    require(!sampled&&!begun,"Duplicate or late command sample");
    sampled=true;
    if(!replay())f.sample=point;
    require(f.sample.has_value(),"Unexpected command sampling boundary");
    return *f.sample;
}
Point Tape::begin(Point point,uint64_t generation,uint64_t inputTick,double seconds){
    auto& f=current();
    require(!full,"Command request budget exhausted");
    require(!begun&&sampled==bool(f.sample),"Command sampling boundary diverged");
    begun=true;
    if(!replay()){
        f.delivery=point;
        f.generation=Time(generation);f.inputTick=Time(inputTick);f.seconds=seconds;
    }
    require(f.generation==Time(generation)&&f.inputTick==Time(inputTick)&&f.seconds==seconds,
            "Command receiving epoch, tick or transport time diverged");
    return f.delivery;
}
void Tape::complete(Bus* bus,uint64_t frame,uint64_t tick){
    auto& f=current();
    if(!replay())f.tick=Time(tick);
    require(begun&&f.frame==frame&&f.tick==Time(tick),"Command completion frame or tick diverged");
    // Query even the old connection's tickets within this bounded batch.
    // Never infer success from the command having been queued or posted.
    for(size_t i=0;i<f.requests;++i){
        auto& row=take.requests[first+i];
        if(!row.receipt)continue;
        require(bus&&row.command.epoch,"Command receipt has no host");
        std::optional<wire::RuntimeReceipt> receipt;
        auto result=bus->receipt(uint64_t(row.connection),uint64_t(*row.command.epoch),row.receipt->ticket,receipt);
        require(result!=Result::Queued&&receipt,"Missing final command receipt");
        if(!replay()){row.delivered=result;row.receipt=receipt;}
        require(row.delivered==result&&row.receipt==receipt,"Command delivery result or sequence diverged");
    }
    first+=f.requests;
    ++cursor;
    open=false;
}

void Tape::finish(){
    require(!open&&first==take.requests.size()&&cursor==take.frames.size(),"Unconsumed command tape");
    if(!replay()){
        verify();
        const auto bytes=nlohmann::json(take).dump();
        require(bytes.size()<=maxBytes,"Command tape byte budget exhausted");
        std::ofstream file(output,std::ios::binary|std::ios::noreplace);
        require(file.is_open(),"Cannot create command tape");
        file.write(bytes.data(),std::streamsize(bytes.size()));
        file.close();
        require(!file.fail(),"Cannot finish command tape");
    }
    std::cout<<"command_tape mode="<<(replay()?"replay":"record")<<" frames="<<cursor
             <<" requests="<<first<<" reserved_bytes="<<reserved()<<'\n';
}
} // namespace studio::control
