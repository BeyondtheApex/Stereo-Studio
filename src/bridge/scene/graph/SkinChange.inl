// Only immutable morph streams change. The graphics queue consumes the
// transfer before it executes a draw with the new bindings. A single lease
// retains the upload and the preceding generation through its timeline point.
struct SkinChange {
    struct Lane {
        Buffer* current{};
        Buffer retired,next;
        VkDeviceSize bytes{};
        std::vector<VkBufferCopy> staged,reuse;
    };
    Device& vk;
    std::array<Lane,3> lanes;
    std::shared_ptr<StaticSurfaces> surfaces;
    SkinStreams::Ranges sources;
    Buffer host;
    VkDeviceSize copied{};
    size_t writes{},commands{};
    VkCommandBuffer cmd{};
    gpu::TimelinePoint point{};

    explicit SkinChange(Device& d):vk(d){}
    ~SkinChange(){if(cmd)vkFreeCommandBuffers(vk.dev,vk.temporary,1,&cmd);}

    // Source span identity is valid while the old and candidate imports
    // both exist. A different offset in the combined destination is fine.
    void plan(size_t i,Buffer& old,const SkinStreams::Ranges& prior,const SkinStreams::Ranges& current){
        if(prior==current)return;
        auto& lane=lanes.at(i);
        lane.current=&old;
        lane.bytes=current.bytes;
        ++writes;
        VkDeviceSize from=0,to=0;
        for(size_t p=0;p<current.parts.size();++p){
            auto part=current.parts[p];
            const auto prev=p<prior.parts.size()?prior.parts[p]:SkinStreams::Ranges::Span{};
            if(part.ptr==prev.ptr&&part.bytes==prev.bytes&&(old.usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT)){
                lane.reuse.push_back({from,to,part.bytes});
                copied+=part.bytes;
            }else{
                lane.staged.push_back({sources.bytes,to,part.bytes});
                sources.parts.push_back(part);
                sources.bytes+=part.bytes;
            }
            from+=prev.bytes;
            to+=part.bytes;
        }
        ensure(to==current.bytes&&to&&from<=old.bytes,"Invalid immutable skin range");
        commands+=size_t(!lane.staged.empty())+size_t(!lane.reuse.empty());
    }
    void prepare(gpu::StagingBudget& budget){
        ensure(sources.bytes&&sources.bytes<=budget.limit(),"Invalid skin staging budget");
        host=vk.buffer(sources.bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,true);
        sources.fill(host.mapped);
        STUDIO_VK(vmaFlushAllocation(host.allocator,host.allocation,0,sources.bytes));
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(host.allocator,host.allocation,&info);
        budget.peakBytes=budget.largest=host.bytes;
        budget.peakAllocated=info.size;
        sources={};
        for(auto& lane:lanes)if(lane.current)
            lane.next=vk.buffer(lane.bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|
                                VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    }
    void enqueue(){
        const auto start=vk.recordStart();
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool=vk.temporary;info.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;info.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(vk.dev,&info,&cmd));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
        for(auto& lane:lanes)if(lane.current){
            const auto target=lane.next.handle;
            if(!lane.staged.empty())
                vkCmdCopyBuffer(cmd,host.handle,target,uint32_t(lane.staged.size()),lane.staged.data());
            if(!lane.reuse.empty())
                vkCmdCopyBuffer(cmd,lane.current->handle,target,uint32_t(lane.reuse.size()),lane.reuse.data());
        }
        for(auto& lane:lanes)if(lane.current)
            bridge::character_upload::publish(cmd,lane.next.handle);
        STUDIO_VK(vkEndCommandBuffer(cmd));
        STUDIO_VK(vk.submit({.source="skin-update",.command=cmd,.recordStart=start},point));
        // No potentially throwing operation between queue acceptance and
        // installing all of the new allocations and their retirement owner.
        for(auto& lane:lanes)if(lane.current){
            lane.retired=std::move(*lane.current);
            *lane.current=std::move(lane.next);
            lane.current=nullptr;
        }
    }
};
