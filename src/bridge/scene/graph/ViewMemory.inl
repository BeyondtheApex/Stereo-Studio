// Admission uses a lower bound from the exact formats, extents, slot and
// sample counts. VMA reports allocation sizes separately after alignment.
// This covers output-plan buffers and images, not the shared world or driver.
static uint64_t minimumViewBytes(const RenderSet& next){
    uint64_t total=0;
    for(auto& batch:next.plan.batches){
        auto& p=next.plan.pipelines[batch.pipeline];
        auto layers=batch.views.size();
        uint64_t pixels=uint64_t(p.extent.width)*p.extent.height*layers;
        total+=Frames*(pixels*12+sizeof(ExtendedScene));
        if(p.needsDisplay)total+=pixels*8;
        if(p.samples>VK_SAMPLE_COUNT_1_BIT)total+=pixels*12*p.samples;
        const auto& filters=next.graph.algorithm(batch.pipeline).filters;
        if(filters)for(auto& target:filters->targets){
            auto d=target.divisor;
            total+=uint64_t((p.extent.width+d-1)/d)*((p.extent.height+d-1)/d)*layers*(target.scalar?2:8);
        }
    }
    for(auto& target:next.plan.targets)
        if(target.adapter==outputs::none&&target.transfer!=outputs::Transfer::Alias)
            total+=uint64_t(target.extent.width)*target.extent.height*target.layers*((target.format==Hdr?8:4)+(target.depth?4:0));
    return total;
}
static uint64_t availableLocalMemory(const Device& vk){
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(vk.gpu,&mem);
    std::array<VmaBudget,VK_MAX_MEMORY_HEAPS> heaps{};
    vmaGetHeapBudgets(vk.allocator,heaps.data());
    uint64_t available=0;
    for(uint32_t i=0;i<mem.memoryHeapCount;++i)if(mem.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT){
        auto& h=heaps[i];
        available+=h.budget-std::min(h.usage,h.budget);
        available+=h.statistics.blockBytes-h.statistics.allocationBytes;
    }
    return available;
}
static uint64_t allocatedViewBytes(const RenderSet& set){
    uint64_t total=0;
    auto add=[&](const auto& object){
        if(!object.allocation)return;
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(object.allocator,object.allocation,&info);
        total+=info.size;
    };
    for(auto& sink:set.sinks){add(sink.storage);if(sink.depth)add(sink.depth->storage);}
    for(auto& b:set.batches){
        for(auto& v:b.slots){add(v.hdr);add(v.depth);add(v.settings);}
        for(auto& image:b.display)add(image);
        add(b.coverage.color);add(b.coverage.depth);
        if(b.filters)total+=b.filters->allocated;
    }
    return total;
}
