// Reservations stay local until the submission has a timeline point.
// A solitary writer needs neither a list allocation nor a second read list.
class OutputRecording {
    using Record=DeferredOutput::Record;
    std::optional<Record> first;
    std::vector<Record> more;
    std::vector<OutputRead> reads;
    std::optional<ReadRequest> amended;
    uint32_t replayIndex=outputs::none;
public:
    bool active()const noexcept{return first.has_value();}
    bool delayed()const noexcept{return replayIndex!=outputs::none;}
    uint32_t retryStream()const noexcept{return replayIndex;}
    void submitted(FrozenCamera* job)noexcept{
        if(first)first->submitted(delayed()&&job?&job->current.following:nullptr);
        for(auto& record:more)record.submitted();
    }
    const ReadRequest& prepare(const ReadRequest& source,const RenderSet& surfaces,
                               StreamOutputs& consumers,FrozenQueue& frozen,Device& device,
                               uint32_t slot,uint64_t serial,bool& deliver){
        const auto& plan=surfaces.plan;
        ensure(!source.replay.depth||(source.replay.source&&source.replay.destination),
               "A deferred depth read requires its color destination");
        const FrozenInfo* replay=nullptr;
        if(source.replay.source){
            auto* job=frozen.find(source.replay.source);
            ensure(job&&job->info.phase==FrozenPhase::Ready,"Missing or unready deferred camera");
            deliver=job->advance(source.replay.stages)==FrozenStage::Complete;
            if(deliver&&!source.replay.destination)replay=&job->info;
        }
        const bool local=source.photo&&!plan.streams.empty();
        if(!local&&!replay)return source;
        auto& request=amended.emplace(source);
        auto book=[&](uint32_t index,const outputs::Target* target,uint32_t id,const FrozenInfo* delayed){
            auto& c=consumers.at(index);
            ensure(c.writer,"Local encoder has no capture sink");
            const auto clip=target&&target->depth?surfaces.projection(*target,slot):CaptureVulkanDepth{};
            const auto& record=first?
                more.emplace_back(c.queue,c.ring,*c.writer,device,slot,serial,target,id,source,delayed,clip):
                first.emplace(c.queue,c.ring,*c.writer,device,slot,serial,target,id,source,delayed,clip);
            const auto& read=record.read();
            if(delayed){
                replayIndex=index;
                if(read.destination){
                    request.replay.destination=read.destination;
                    request.replay.depth=read.depth;
                }
                else request.replay={};
            }else if(read.destination){
                if(&record==&*first&&source.outputs.empty()){
                    request.outputs={&read,1};
                }else{
                    if(reads.empty()){
                        reads.reserve(request.outputs.size()+plan.streams.size());
                        reads.assign(request.outputs.begin(),request.outputs.end());
                    }
                    reads.push_back(read);
                    request.outputs=reads;
                }
            }
        };
        if(replay)book(replay->stream,nullptr,outputs::none,replay);
        if(local){
            request.photo=false; // Explicit routes replace the implicit stereo read.
            auto selected=source.streams;
            for(uint32_t i=0;i<plan.streams.size();++i){
                if(source.streams.any()&&!source.streams.test(i))continue;
                ensure(!replay||replay->stream!=i,"Two samples for the same encoder in one submission");
                selected.reset(i);
                const auto target=plan.streams[i].target;
                book(i,&plan.targets[target],target,nullptr);
            }
            ensure(selected.none(),"Unknown local encoder index");
        }
        return request;
    }
};
