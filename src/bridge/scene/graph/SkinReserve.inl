// Workers own only unbound allocations and fully retired pages. A transfer
// queued after every draw of the previous version can retain the old bindings
// without making the frame owner wait for those draws at publication.
struct SkinReserve {
    using Clock=std::chrono::steady_clock;
    static constexpr VkBufferUsageFlags usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    struct Pages {
        std::array<Buffer,Frames> values,joints,weights;
        double allocationMs{};
        uint64_t revision{};
    };
    struct Released {uint64_t bytes{};double ms{};};
    struct Release {
        Pages pages;
        gpu::TimelinePoint through{};
        Released operator()(std::stop_token){
            const auto begin=Clock::now();
            uint64_t bytes=0;
            for(auto* group:{&pages.values,&pages.joints,&pages.weights})for(auto& page:*group){
                bytes+=page.bytes;
                page.clear();
            }
            return Released{bytes,std::chrono::duration<double,std::milli>(Clock::now()-begin).count()};
        }
    };
    std::optional<jobs::Ticket<Pages>> allocating;
    std::optional<jobs::Ticket<Released>> retiring;
    std::optional<Pages> ready;
    std::optional<Release> delayed;

    void reportRelease()noexcept{
        if(!retiring||!retiring->ready())return;
        try{
            const auto revision=retiring->generation();
            const auto result=retiring->take(revision);
            std::printf("asset_release=%llu released_bytes=%llu background_ms=%.6f\n",
                        revision,result.bytes,result.ms);
        }catch(...){/* shutdown can cancel work before execution */}
        retiring.reset();
    }
    void retire(gpu::TimelinePoint through={})noexcept{
        delayed.emplace(std::move(*ready),through);
        ready.reset();
    }
    void complete(gpu::TimelinePoint point)noexcept{
        if(delayed&&delayed->through==point)delayed->through={};
    }
    void finish(Jobs& pool)noexcept{
        if(ready)retire(); // rejected or superseded before submission
        if(!delayed||delayed->through)return;
        // A full worker pool rejects the request before moving the callback.
        // Retry at the next poll instead of freeing large pages on this frame.
        try{
            const auto revision=delayed->pages.revision;
            retiring=pool.trySubmit(revision,std::move(*delayed));
            if(retiring)delayed.reset();
        }catch(...){delayed.reset();} // allocation failure in the queue itself
    }
    bool prepare(Device& device,Jobs& pool,uint64_t revision,CastView cast,VkDeviceSize activeBytes){
        reportRelease();
        ensure(!ready,"Previous topology reservation was not consumed");
        if(allocating){
            ensure(allocating->generation()==revision,"Overlapping topology reservations");
            if(!allocating->ready())return false;
            auto job=std::move(*allocating);
            allocating.reset();
            ready=job.take(revision);
            return true;
        }
        if(!pool.count()||!activeBytes)return true;
        const auto limit=device.props.limits.maxStorageBufferRange/sizeof(SurfaceVertex);
        size_t n=0;
        for(auto& actor:cast){
            ensure(actor.character&&actor.character->vertices().size()<=limit-n,
                   "Animated cast exceeds storage buffer limit");
            n+=actor.character->vertices().size();
        }
        const auto bytes=n*sizeof(SurfaceVertex);
        if(!bytes||bytes==activeBytes)return true;
        if(delayed&&delayed->through){
            // A paused host can replace assets without drawing another frame.
            const auto status=delayed->through.query(device.dev);
            if(status==VK_NOT_READY)return false;
            STUDIO_VK(status);
            delayed->through={};
        }
        if(delayed)finish(pool);
        if(retiring||delayed)return false; // at most one extra generation
        allocating=pool.trySubmit(revision,[&device,bytes,revision](std::stop_token stop){
            const auto begin=Clock::now();
            Pages pages;
            pages.revision=revision;
            for(auto& page:pages.values){
                if(stop.stop_requested())throw jobs::Cancelled();
                page=device.buffer(bytes,usage);
            }
            pages.allocationMs=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
            return pages;
        });
        return false;
    }
    void shutdown()noexcept{
        if(allocating){
            allocating->cancel();
            allocating->waitOnShutdown();
            allocating.reset();
        }
        if(retiring){
            retiring->waitOnShutdown();
            reportRelease();
        }
        ready.reset();
        // Leave a submitted generation in its renderer owner. It is destroyed
        // only after completion, even if device failure defers destruction.
    }
};
