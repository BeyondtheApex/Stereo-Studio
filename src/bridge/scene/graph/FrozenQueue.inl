// Count the GPU work already submitted, in microseconds. Timestamps arrive
// several display frames after recording. Permit a single unmeasured pass,
// then charge its actual GPU time against subsequent presentation budgets.
// Long draws cannot be preempted. A budget overrun delays further work.
struct CameraAllowance {
    uint64_t generation{},materials{},stage{},resume{};
    bool outstanding{};
    std::array<uint64_t,3> estimate{};
    bool known(const FrozenInfo& info)const noexcept{
        return generation==info.program&&materials==info.materials&&stage==info.stage;
    }
    uint32_t permit(const FrozenInfo& info,uint32_t limit,uint64_t frame)const noexcept{
        if(!limit)return UINT32_MAX; // event camera, no progressive cap
        // A completed job can already belong to the writer while its GPU
        // timings are still outstanding. Do not speculate on the next job.
        if(outstanding||frame<resume)return 0;
        if(!known(info))return 1;
        uint64_t cost=0;
        uint32_t passes=0;
        for(unsigned i=unsigned(info.next);i<estimate.size();++i){
            if(!estimate[i]||estimate[i]>limit-cost)break;
            cost+=estimate[i];++passes;
        }
        // A pass larger than one budget gets its own frame. The debt is
        // amortized over subsequent frames rather than starving the camera.
        return std::max(1u,passes);
    }
    void charge(const FrozenInfo& info,FrozenStage first,uint32_t limit,uint64_t frame,
                double elapsedMs,FrozenBudget& stats){
        if(!limit)return;
        ensure(outstanding&&elapsedMs>=0&&std::isfinite(elapsedMs),"Missing deferred GPU timestamp");
        outstanding=false;
        const auto us=std::max<uint64_t>(1,uint64_t(std::ceil(elapsedMs*1000.)));
        stats.gpuUs+=us;
        stats.maxBatchUs=std::max(stats.maxBatchUs,us);
        ++stats.measured;
        stats.overBudget+=us>limit;
        if(!known(info)){
            estimate={};generation=info.program;materials=info.materials;stage=info.stage;
        }
        auto start=uint32_t(first),end=uint32_t(info.next);
        if(end-start==1)estimate[start]=us;
        else if(us>limit)std::fill(estimate.begin()+start,estimate.begin()+end,0);
        resume=std::max(resume,frame+(us+limit-1)/limit);
    }
};

// Queues, budgets, reservations and pause controls belong to the consumer.
// A delayed replay carries its owning stream across generation changes.
struct StreamOutput {
    Capture* writer{};
    CaptureRing ring;
    DeferredOutput queue;
    std::unique_ptr<ExposurePass> exposure;
    CameraAllowance allowance;
    bool paused{};
};
using StreamOutputs=std::deque<StreamOutput>;

// One owner per requested immutable version. Entries have stable addresses
// until their last submission retires. Capacity and memory are independent.
struct FrozenQueue {
    uint32_t managed{},cursor{};
    FrozenCamera* ordered(bool last,uint32_t stream=outputs::none)const noexcept{
        FrozenCamera* found=nullptr;
        for(auto& ptr:slots)if(ptr&&ptr->managed&&ptr->info.phase!=FrozenPhase::Cancelling&&
                              (stream==outputs::none?ptr->info.next!=FrozenStage::Complete:ptr->wants(stream))){
            if(!found||(last?ptr->ticket.id>found->ticket.id:ptr->ticket.id<found->ticket.id))
                found=ptr.get();
        }
        return found;
    }
    FrozenCamera* oldest()const noexcept{return ordered(false);}
    struct Scheduled {
        std::optional<ReadRequest> copy;
        std::vector<FreezeCamera> shutters;
        const ReadRequest& plan(FrozenQueue& owner,const outputs::Plan& current,
                                const StreamOutputs& outputs,uint64_t serial,const ReadRequest& supplied){
            const bool expose=supplied.photo&&current.frozen;
            if(!expose&&!owner.managed)return supplied;
            ensure(supplied.freeze.empty()&&!supplied.replay.source&&!supplied.replay.destination&&!supplied.replay.depth,
                   "Scheduled camera cannot also take manual GPU jobs");
            // Oldest first per consumer. A paused reader cannot prevent
            // another reader's independent stages from making progress.
            FrozenCamera* waiting=nullptr;
            if(owner.managed)for(uint32_t step=0;step<outputs.size();++step){
                const auto i=uint32_t((owner.cursor+step)%outputs.size());
                auto* first=owner.ordered(false,i);
                if(!first||first->info.phase!=FrozenPhase::Ready)continue;
                const auto& consumer=outputs[i];
                const auto allowed=consumer.paused?0:consumer.allowance.permit(first->info,first->limitUs,serial);
                if(!allowed){if(!waiting)waiting=first;continue;}
                first->select(i);
                copy.emplace(supplied);
                copy->replay={first->ticket,nullptr,allowed};
                break;
            }
            if(!copy&&waiting){
                copy.emplace(supplied);
                copy->replay={waiting->ticket,nullptr,0};
            }
            if(expose){
                ensure(owner.stats.capacity,"Configure a positive camera budget before the first shutter");
                if(!copy)copy.emplace(supplied);
                OutputSet direct;
                for(uint32_t i=0;i<current.streams.size();++i){
                    if(supplied.streams.any()&&!supplied.streams.test(i))continue;
                    auto& stream=current.streams[i];
                    if(stream.frozen==gpu::outputs::none){direct.set(i);continue;}
                    const auto& target=current.targets[stream.target];
                    ensure(!supplied.depth||target.depth,"Frozen file target has no bound depth plane");
                    ensure(!target.depth||supplied.options.exr,"Frozen depth requires an EXR destination");
                    shutters.push_back({stream.target});
                }
                copy->freeze=shutters;copy->photo=direct.any();copy->streams=direct;
            }
            return copy?*copy:supplied;
        }
    };

    FrozenBudget stats{};
    std::vector<std::unique_ptr<FrozenCamera>> slots;

    FrozenCamera* find(FrozenTicket ticket)const noexcept{
        if(ticket)for(auto& ptr:slots)if(ptr&&ptr->ticket==ticket)return ptr.get();
        return nullptr;
    }
    void refuse(DeferredOutput& queue,const ReadRequest& request,const outputs::Target& target)noexcept{
        auto extent=target.extent;
        auto stream=target.stream;
        CaptureFrame gap{};
        gap.width=extent.width;gap.height=extent.height;gap.layers=target.layers;
        gap.eye=target.layers==1?CaptureEye::Mono:CaptureEye::Left;
        gap.id=request.id;gap.version=request.version;gap.timeSeconds=request.seconds;
        gap.outputs=request.options;gap.timing=request.timing;
        if(auto* prior=ordered(true,stream)){
            prior->gap(stream).append(std::move(gap),1,request.id);
        }else{
            DeferredOutput::Gap pending;
            pending.append(std::move(gap),1,request.id);
            queue.rejectAfterQueue(pending);
        }
    }
    bool cancelVersion(uint64_t version,DeferredOutput& queue,uint32_t stream){
        for(auto& entry:slots)if(entry&&entry->managed&&entry->info.version==version&&
                                entry->info.phase!=FrozenPhase::Cancelling&&entry->wants(stream)){
            auto& job=*entry;
            auto& gap=job.gap(stream);
            if(gap.count){
                FrozenCamera* prior=nullptr;
                for(auto& p:slots)if(p&&p->managed&&p->wants(stream)&&p->ticket.id<job.ticket.id&&
                   p->info.phase!=FrozenPhase::Cancelling&&
                   (!prior||p->ticket.id>prior->ticket.id))prior=p.get();
                if(prior)prior->gap(stream).merge(gap);
                else queue.rejectAfterQueue(gap);
            }
            if(job.remove(stream)){
                ++stats.cancelled;
                if(job.info.phase==FrozenPhase::Ready&&job.info.next==FrozenStage::Readback)trim(job);
                return true;
            }
            return cancel(job.ticket);
        }
        return false;
    }
    // Admission and retirement are inverse operations. A ticket reports
    // its whole footprint, while the queue charges a pinned allocation once
    // until its last user retires. Includes cancelled but in-flight users.
    uint64_t exclusive(const FrozenCamera& job)const noexcept{
        auto bytes=job.info.heldBytes;
        if(!job.surfaces||!stats.live)return bytes;
        bool stage=false,surfaces=false,others=false;
        auto retained=[&](const auto& entry){
            return entry&&entry.get()!=&job&&entry->surfaces;
        };
        for(const auto& entry:slots)if(retained(entry)){
            others=true;
            stage|=entry->stage==job.stage;
            surfaces|=entry->surfaces==job.surfaces;
            if(stage&&surfaces)return job.info.storageBytes;
        }
        if(!others)return bytes;
        if(stage)bytes-=job.stage->bytes;
        if(surfaces)return bytes-job.surfaces->bytes;
        // A material edit can keep a subset of an older descriptor table.
        // Compare actual owners, since the same key may be reintroduced.
        const auto& data=*job.surfaces;
        auto shared=[&](auto owns){
            for(const auto& entry:slots)if(retained(entry)&&owns(*entry->surfaces))return true;
            return false;
        };
        if(shared([&](const auto& other){return other.indices==data.indices;}))
            bytes-=allocationSize(data.indices->allocator,data.indices->allocation);
        for(const auto& image:data.textures)if(shared([&](const auto& other){
            auto it=std::ranges::lower_bound(other.textures,image.key,{},&MaterialImage::key);
            return it!=other.textures.end()&&it->image==image.image;
        }))bytes-=allocationSize(image.image->allocator,image.image->allocation);
        return bytes;
    }
    void release(FrozenCamera* job)noexcept{
        for(auto& entry:slots)if(entry.get()==job){
            if(job->managed)--managed;
            stats.reserved-=exclusive(*job);--stats.live;entry.reset();return;
        }
    }
    // Never trim while commands refer to the previous set of readers.
    // Completion, ready-state withdrawal and the drained tail may each
    // remove the final consumer of an attachment or conversion.
    void trim(FrozenCamera& job)noexcept{
        const bool releaseAssets=job.info.next==FrozenStage::Readback;
        const auto before=releaseAssets?exclusive(job):0;
        job.trim();
        if(releaseAssets)stats.reserved-=before-job.info.heldBytes;
    }
    void finish(FrozenCamera*& submitted){
        if(!submitted)return;
        auto* job=std::exchange(submitted,nullptr);
        if(job->pool)ensure(job->pool->retire(0),"Deferred camera completion mismatch");
        if(job->info.phase==FrozenPhase::Cancelling){release(job);return;}
        if(job->info.next==FrozenStage::Complete){
            if(!job->remove(job->info.stream)){release(job);return;}
            // Later consumers copy from the same immutable attachments.
            job->info.next=FrozenStage::Readback;
        }
        if(job->info.phase==FrozenPhase::Rendering)trim(*job);
        job->info.phase=FrozenPhase::Ready;
    }
    bool cancel(FrozenTicket token){
        auto* job=find(token);
        if(!job||job->info.phase==FrozenPhase::Cancelling)return false;
        ++stats.cancelled;
        if(job->info.phase==FrozenPhase::Ready)release(job);
        else job->info.phase=FrozenPhase::Cancelling;
        return true;
    }
    // No allocations, scans or command recording when nothing was requested.
    struct Record {
        FrozenQueue& owner;
        FrozenCamera* replay{};
        FrozenStage end{};
        bool paused{};
        struct Admission {
            FreezeCamera* result{};
            uint32_t pipeline{};
            std::unique_ptr<FrozenCamera> job;
            std::unique_ptr<FrozenCamera>* dst{};
            uint64_t charge{};
            std::vector<FreezeCamera*> joined;
        };
        std::vector<Admission> writes;
        size_t joined{};
        ~Record(){
            for(auto& write:writes)if(write.job)write.job->pool->cancel();
            if(replay&&replay->pool)replay->pool->cancel();
        }
        void prepare(auto& app,Frame& f,const auto& s,const ReadRequest& request){
            auto& plan=app.active->plan;
            const auto& stats=owner.stats;
            if(request.replay.source||request.replay.destination){
                replay=owner.find(request.replay.source);
                ensure(replay&&replay->info.phase==FrozenPhase::Ready,"Missing or unready deferred camera");
                end=replay->advance(request.replay.stages);
                ensure(end!=FrozenStage::Complete||request.replay.destination,"Missing camera destination");
                ensure(!request.replay.depth||(replay->info.depth&&end==FrozenStage::Complete),
                       "Depth requires the final stage of a paired camera");
                if(end==replay->info.next){replay=nullptr;paused=true;}
            }
            if(request.freeze.empty())return;
            ensure(f.delayedWrites.empty(),"Unretired snapshot slots");
            f.delayedWrites.reserve(request.freeze.size());
            writes.reserve(request.freeze.size());
            auto available=stats.limit-stats.reserved;
            auto slot=owner.slots.begin();
            OutputSet selected;
            for(auto& ask:request.freeze){
                ensure(!ask.result&&ask.target<plan.targets.size(),"Invalid deferred camera target or reused request");
                const auto& target=plan.targets[ask.target];
                ensure(target.stream!=outputs::none&&!selected.test(target.stream),
                       "Missing or duplicate deferred target");
                selected.set(target.stream);
                ensure(plan.canFreeze(target),"Deferred raster requires independent linear camera inputs");
                const auto pipeline=target.routes.front().pipeline;
                if(plan.streams.at(target.stream).frozen!=outputs::none){
                    auto prior=std::ranges::find(writes,pipeline,&Admission::pipeline);
                    if(prior!=writes.end()){prior->joined.push_back(&ask);continue;}
                }
                writes.push_back({&ask,pipeline});
            }
            ensure(s.simulation||(!s.gpu.buffer&&!s.padVertices()&&!s.waterVertices()),
                   "Missing published physics for deferred raster");
            // Determine the batch union and largest conversion before charging
            // this version. Never admit a reader on a partially funded capture.
            auto accepted=writes.begin();
            for(auto& write:writes){
                while(slot!=owner.slots.end()&&*slot)++slot;
                if(slot==owner.slots.end())break;
                const auto& target=plan.targets[write.result->target];
                const auto& stream=plan.streams[target.stream];
                auto job=std::make_unique<FrozenCamera>(app,f,s,request,target,write.joined);
                const auto charge=accepted==writes.begin()?owner.exclusive(*job):job->info.storageBytes;
                if(charge>available)continue;
                available-=charge;
                job->managed=stream.frozen!=outputs::none;
                if(job->managed)job->limitUs=plan.schedule(stream).budgetUs;
                joined+=write.joined.size();
                write.charge=charge;write.job=std::move(job);write.dst=&*slot;
                if(&*accepted!=&write)*accepted=std::move(write);
                ++accepted;++slot;
            }
            writes.erase(accepted,writes.end());
        }
        void submitted(Frame& frame,StreamOutputs& consumers,size_t asked,bool tail=false){
            auto& stats=owner.stats;
            if(paused)++stats.paused;
            stats.rejected+=asked-writes.size()-joined;
            stats.joined+=joined;
            if(replay){
                if(!tail){
                    if(replay->limitUs)consumers[replay->info.stream].allowance.outstanding=true;
                    owner.cursor=replay->info.stream+1;
                }
                frame.replayStream=replay->info.stream;
                if(replay->pool)replay->pool->submitted(frame.point);
                replay->executing=replay->info.next;
                replay->info.phase=FrozenPhase::Rendering;
                stats.stages+=uint32_t(end)-uint32_t(replay->info.next);
                ++stats.submissions;
                replay->info.next=end;
                stats.maxLag=std::max(stats.maxLag,frame.serial-replay->info.frame);
                if(end==FrozenStage::Complete){
                    ++stats.deliveries;
                    if(!std::exchange(replay->delivered,true))++stats.drawn;
                }
                frame.delayedRead=std::exchange(replay,nullptr);
            }
            for(auto& write:writes){
                auto& capture=write.job;
                capture->pool->submitted(frame.point);
                if(capture->managed)++owner.managed;
                ++stats.live;++stats.captured;
                stats.reserved+=write.charge;
                stats.peak=std::max(stats.peak,stats.reserved);
                frame.delayedWrites.push_back(capture.get());write.result->result=capture->ticket;
                for(auto* alias:write.joined)alias->result=capture->ticket;
                *write.dst=std::move(capture);
            }
        }
    };
};
