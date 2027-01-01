#pragma once
#include "Playback.hpp"
#include "Port.hpp"
#include "Tape.hpp"
#include "../Launch.hpp"
#include "../devices/Receipts.hpp"
#include "capture/Capture.hpp"
#include "bridge/scene/SceneRenderer.hpp"

namespace studio::control {
// The player owns this adapter. No pointers to the world, renderer, or
// producers cross the mailbox. GPU retirements can trail displayed samples.
class Endpoint {
    std::optional<Port> port;
    std::unique_ptr<Bus> bus;
    Tape* tape;
    Point cut()const noexcept{return port?Point{Time(port->connection()),now()}:Point{};}
    Input external;
    std::optional<wire::RuntimeFrame> last;
    std::uint64_t world{},firstFrame{};
    Time reloadApplied{},reloadFailed{};
    const bool desktop,xr,realtime,readOnly;
public:
    Endpoint(const Options& options,bool realtime,native::Runtime* modules=nullptr,Tape* commands=nullptr)
        :bus(modules?std::make_unique<Bus>(*modules):nullptr),tape(commands),
         external(!options.headless,options.xr),desktop(!options.headless),xr(options.xr),realtime(realtime),
         readOnly(options.exact||options.pipelineSimulation){
        if(tape)tape->bind(bus.get());
        if(!options.ipc.empty())port.emplace(options.ipc);
        ensure(port||tape,"Missing command source");
    }
    void begin(uint64_t epoch,uint64_t tick,double seconds){
        if(!bus&&!tape)return;
        const auto point=tape?tape->begin(cut(),epoch,tick,seconds):cut();
        if(bus)bus->begin(uint64_t(point.connection),epoch,point.clockUs);
    }
    void complete(uint64_t frame,uint64_t tick){
        if(bus)bus->complete(frame,tick);
        if(tape)tape->complete(bus.get(),frame,tick);
    }
    void reloaded(std::uint64_t revision)noexcept{reloadApplied=Time(revision);}
    void rejected(std::uint64_t revision)noexcept{reloadFailed=Time(revision);}
    void published(std::uint64_t epoch,const Measure& m,const FixedPublication& shown,
                   const Inputs& sampled,const HandIntent& left,const HandIntent& right)noexcept{
        if(world!=epoch){world=epoch;firstFrame=m.frame;}
        last=wire::RuntimeFrame{
            Time(m.frame),Time(m.presentation),Time(m.tick),
            m.sampleSeconds,m.simulationSeconds,m.displaySeconds,m.presented,m.ms,m.wait,
            m.physics,m.prepareMs,m.record,m.inputAgeMs};
        last->snapshot=devices::publication(shown.version);
        if(shown.raw)last->raw=devices::publication(shown.raw);
        if(sampled.camera.source)last->camera=sampled.camera;
        if(left.origin.source)last->left=left.origin;
        if(right.origin.source)last->right=right.origin;
        const auto& s=shown.solved;
        if(s.input.source)last->solved=devices::solved(s);
    }
    void sample(Inputs& controls,std::uint64_t epoch){
        const auto point=tape?tape->sample(cut()):cut();
        external.sample(controls,uint64_t(point.connection),epoch,point.clockUs);
    }
    void poll(Playback& target,std::uint64_t epoch,bool suspended,std::uint64_t reloadRequested,
              const SceneRenderer& renderer,std::span<const std::unique_ptr<Capture>> writers,
              std::uint64_t requested,bool recorded,
              std::uint64_t waitingInputs=0){
        Receiver receiver{external,target,bus.get(),epoch,readOnly,recorded,tape!=nullptr};
        if(tape&&tape->poll(receiver))return;
        if(bus)bus->expire(port->connection(),epoch,now());
        port->poll([&](const Request& request)noexcept{
            const auto point=cut();
            auto reply=tape?tape->issue(receiver,request,point):receiver.accept(request,point);
            if(reply.source)return reply;
            if(reply.result!=Result::Snapshot&&
               !(request.command.op==Op::Subscribe&&reply.result==Result::Applied))return reply;
            const auto op=request.command.op;
            if(request.command.port||op==Op::Receipt){
                const auto result=bus?bus->request(request,reply,readOnly||recorded):Result::Disabled;
                if(result!=Result::Snapshot||op==Op::Port||op==Op::Receipt){
                    reply.result=result;
                    return reply;
                }
            }
            auto& status=reply.status.emplace();
            if(bus)bus->telemetry(status);
            status.paused=target.paused;status.recording=target.recording;
            status.captureEnabled=target.captureEnabled&&!readOnly;
            status.desktop=desktop;status.xr=xr;status.realtime=realtime;status.suspended=suspended;
            status.view=wire::RuntimeView(target.view);
            status.style=wire::RuntimeStyle(target.controls.style);
            status.sourceCount=external.count();
            status.inputTake=recorded;
            status.cameraOwned=external.owned();
            status.cameraSampleUs=external.sampleTime();
            status.reloadRequested=Time(reloadRequested);
            if(waitingInputs)status.reloadWaiting=Time(waitingInputs);
            status.reloadApplied=reloadApplied;status.reloadFailed=reloadFailed;
            CaptureProgress total;
            bool ready=true;
            for(auto& writer:writers){
                auto progress=writer->tryProgress();
                if(!progress){ready=false;break;}
                total.written+=progress->written;total.dropped+=progress->dropped;
                total.failed+=progress->failed;total.pending+=progress->pending;
            }
            if(writers.empty())status.captures=wire::RuntimeCaptures{Time(requested)};
            else if(ready)
                status.captures=wire::RuntimeCaptures{Time(requested),Time(total.written),
                    Time(total.dropped),Time(total.failed),Time(total.pending)};
            if(last&&world==epoch){
                status.sample=last;
                const auto gpu=renderer.lastTiming();
                if(gpu.total>=0&&gpu.frame>=firstFrame&&Time(gpu.frame)<=last->frame)
                    status.gpu=wire::RuntimeGpu{Time(gpu.frame),gpu.total,Time(gpu.uploadBytes),
                        Time(gpu.readbackBytes),gpu.draws};
            }
            return reply;
        });
    }
};
} // namespace studio::control
