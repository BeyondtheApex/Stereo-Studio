#include "ViewMemory.inl"
// Binding an action to a capture consumer belongs to the application. The
// GPU output compiler only validates clocks and immutable image dependencies.
static void admitStreams(const outputs::Plan& plan){
    ensure(plan.runnable(),"This submission needs compatible display, fixed or event consumers");
}
static bool fitsSinks(const RenderSet& set,const outputs::Plan& candidate){
    const auto& targets=set.plan.targets;
    if(targets.size()!=candidate.targets.size())return false;
    for(size_t i=0;i<targets.size();++i){
        const auto& a=targets[i];
        const auto& b=candidate.targets[i];
        // A new transfer class can need a real image in place of an alias,
        // another graphics pipeline or prebuilt single-layer image views.
        if(bool(a.depth)!=bool(b.depth)||a.transfer!=b.transfer||a.drawMask!=b.drawMask||a.format!=b.format||a.adapter!=b.adapter)return false;
    }
    return true;
}
static void publishRoutes(RenderSet& set,outputs::Plan& candidate)noexcept{
    set.plan.streams.swap(candidate.streams);
    set.plan.foreground=candidate.foreground;
    set.plan.frozen=candidate.frozen;
    auto& targets=set.plan.targets;
    for(size_t i=0;i<targets.size();++i){
        auto& a=targets[i];
        auto& b=candidate.targets[i];
        a.routes.swap(b.routes);
        a.depth.swap(b.depth);
        a.aliasBatch=b.aliasBatch;a.clear=b.clear;
        a.extent=b.extent;a.usage=b.usage;
    }
}

#include "OutputAdapters.inl"

// A recording uses the previous target objects and descriptor sets until
// submit. The resulting VkCommandBuffer owns its draw and copy parameters.
// Only publish routes between submissions, never replace those objects while
// earlier frame slots can still retire against this RenderSet.
bool SceneRenderer::rebindOutputs(std::shared_ptr<const wire::OutputPlan> next){
    ensure(!impl->preparedTicket&&!impl->pending,"Cannot rebind outputs during preparation");
    auto* set=impl->active.get();
    if(!next||!set||!set->explicitPlan())return false;
    const auto& old=*set->graph.outputs;
    if(old.pipelines!=next->pipelines||old.targets!=next->targets)return false;

    // Resolve through the regular compiler, including XR projection order,
    // overlapping regions, conversions and physical viewport limits.
    auto candidate=outputs::compile(*next,set->limits);
    outputs::validate(impl->vk.gpu,candidate);
    admitStreams(candidate);
    if(!fitsSinks(*set,candidate))return false;
    // Binding edits can remove the only foreground consumer of a view.
    // Names and grouping did not change, but its clock must still be active.
    if(!set->compute.projections.empty())(void)set->compute.execution->projections(candidate);
    publishRoutes(*set,candidate);
    for(auto& a:impl->adapters)a.rejectedGeneration=0;
    set->graph.outputs=std::move(next);
    if(impl->traceGraph)std::printf("gpu_output_rebind targets=%zu routes=%zu\n",
        set->plan.targets.size(),set->graph.outputs->bindings.size());
    return true;
}

// Keep an existing pipeline only when local nodes change the fused UBO
// values or shadow demand. Previous submissions retain their own settings,
// descriptors, filter images and pipeline handles until frame retirement.
bool SceneRenderer::rebindAlgorithms(const GraphPlan& next){
    ensure(!impl->preparedTicket&&!impl->pending,"Cannot rebind algorithms during preparation");
    auto* set=impl->active.get();
    if(!next.outputs||!set||!set->explicitPlan())return false;
    if(!set->graph.equivalent(next))return false;
    const auto& old=*set->graph.outputs;
    const auto& proposed=*next.outputs;
    if(old.version!=proposed.version||old.pipelines.size()!=proposed.pipelines.size()||
       old.targets!=proposed.targets||old.bindings!=proposed.bindings)return false;
    next.checkAlgorithms();
    bool changed=false;
    for(uint32_t i=0;i<old.pipelines.size();++i){
        const auto& a=old.pipelines[i];
        const auto& b=proposed.pipelines[i];
        if(!a.sameExceptNodes(b))return false;
        if(a.nodes==b.nodes)continue;
        const auto& before=set->graph.algorithm(i).filters;
        const auto& after=next.algorithm(i).filters;
        if(before!=after&&(!before||!after||*before!=*after))return false;
        changed=true;
    }
    if(!changed)return false;
    // All checks precede publication. Preserve identical algorithms even
    // if their logical node names or order in the source file have changed.
    unsigned invalidated=0;
    for(size_t i=0;i<set->batches.size();++i){
        auto& batch=set->batches[i];
        const auto pipeline=set->plan.batches[i].pipeline;
        if(!set->graph.algorithm(pipeline).equivalent(next.algorithm(pipeline))){
            invalidated+=unsigned(batch.historyMask!=0);
            batch.historyMask=0;
        }
        batch.algorithm=next.localAlgorithm(pipeline);
    }
    set->graph.outputs=next.outputs;
    set->graph.algorithms=next.algorithms;
    set->historyBytes=0;
    if(impl->traceGraph)std::printf("gpu_algorithm_rebind batches=%zu invalidated=%u\n",set->batches.size(),invalidated);
    return true;
}

ComputeLayer SceneRenderer::Impl::buildCompute(const GraphPlan& graph){
    ComputeLayer layer;
    if(!graph.compute)return layer;
    if(active&&graph.sameCompute(active->graph))layer.execution=active->compute.execution;
    else{
        layer.execution=std::make_shared<gpu::compute::Execution>(vk,*graph.compute,Frames,&sources.catalog);
        // Validate actual buffer reads without submitting or advancing state.
        layer.execution->prepare(vk);
    }
    const auto& draws=graph.compute->plan().draws;
    layer.draws=draws&&!draws->empty();
    layer.palettes=layer.execution->paletteSlots();
    const auto ports=layer.execution->ports();
    layer.sources=sources.compile(ports);
    layer.records=records.compile(vk,ports,Frames,!active);
    return layer;
}

void SceneRenderer::rebindCompute(const GraphPlan& graph){
    auto* set=impl->active.get();
    ensure(set&&!impl->preparedTicket&&!impl->pending,"Cannot replace compute during preparation");
    auto candidate=std::make_shared<ComputeLayer>(impl->buildCompute(graph));
    if(candidate->execution)candidate->projections=candidate->execution->projections(set->plan);
    if(!candidate->palettes.empty()){
        ensure(candidate->palettes.size()==Frames,"Missing skin palette slot");
        for(size_t i=0;i<Frames;++i)
            ensure(candidate->palettes[i].range==impl->frame[i].joints.bytes,
                   "Skin palette does not match the installed cast");
    }
    // All failure points precede the swap. Earlier slots may own different
    // generations already. Only the unpinned readers belong to this one.
    static_assert(std::is_nothrow_swappable_v<ComputeLayer>);
    std::swap(*candidate,set->compute);
    set->graph.compute=graph.compute;
    unsigned readers=0;
    for(auto& f:impl->frame)if(f.pending&&f.computed&&!f.previousCompute){
        f.previousCompute=candidate;
        ++readers;
    }
    for(auto& batch:set->batches)batch.historyMask=0;
    if(impl->traceGraph)std::printf("gpu_compute_rebind old_readers=%u enabled=%u inputs=%zu palettes=%zu\n",
        readers,unsigned(bool(set->compute.execution)),set->compute.records.requested.size(),set->compute.palettes.size());
}

void SceneRenderer::Impl::build(const fs::path& folder,const GraphPlan& graph,const fs::path& pressureFolder){
    graph.checkAlgorithms();
    auto fresh=std::make_unique<RenderSet>();
    const bridge::ScenePrograms programs(pipelines,folder);
    fresh->graph=graph;fresh->root=folder;fresh->pressure=pressureFolder;
    if(graph.sampling){
        if(active&&graph.sameSampling(active->graph))fresh->sampler=active->sampler;
        else fresh->sampler=std::make_shared<bridge::SamplePass>(vk,Frames,graph.sampling);
    }
    fresh->compute=buildCompute(graph);
    auto& plan=fresh->plan;
    constexpr uint32_t cameraViews=uint32_t(std::size(StereoView{}.eye));
    auto& endpoints=fresh->endpoints;
    uint32_t xrViews=0;
    using wire::TargetKind;
    for(auto& adapter:adapters){
        auto e=adapter.endpoint();
        if(e.kind==TargetKind::XR){
            ensure(fresh->projectionAdapter==outputs::none,"A projection source is already attached");
            ensure(!e.projections.empty(),"Missing projection order");
            xrViews=uint32_t(e.projections.size());
            fresh->projectionAdapter=uint32_t(endpoints.size());
        }
        endpoints.push_back(e);
    }
    fresh->routed.resize(endpoints.size());
    std::map<std::pair<VkFormat,uint32_t>,KernelRef> displays;
    auto presentation=[&](VkFormat format,uint32_t mask){
        auto& p=displays[{format,mask}];
        if(!p)p=programs.raster("fullscreen","present",format,false,mask);
        return p;
    };
    if(graph.outputs){
        auto& limits=fresh->limits;
        limits=outputs::capabilities(vk.gpu,size,shaderWidth,cameraViews,xrViews,graph.samples,endpoints);
        limits.linearEncoder=true;
        plan=outputs::compile(*graph.outputs,limits,active&&active->explicitPlan()?&active->plan:nullptr);
        outputs::validate(vk.gpu,plan);
        admitStreams(plan);
        if(active&&consumers.front().writer){
            ensure(std::max<size_t>(1,plan.streams.size())==consumers.size(),
                   "Cannot change the number of active writers during a take");
            if(consumers.size()>1)for(size_t i=0;i<consumers.size();++i){
                const auto& prior=active->plan;
                ensure(prior.targets[prior.streams[i].target].name==plan.targets[plan.streams[i].target].name,
                       "Cannot replace an active writer with a different target");
            }
        }
        for(const auto& stream:plan.streams)
            ensure(!plan.schedule(stream).budgetUs||vk.timestampBits,
                   "A progressive camera needs device timestamps for budget accounting");
        if(!plan.streams.empty())fresh->selection=plan.phases;
        fresh->minimumBytes=minimumViewBytes(*fresh);
        auto budget=availableLocalMemory(vk);
        if(fresh->minimumBytes>budget)
            throw std::invalid_argument("Output attachments require at least "+std::to_string(fresh->minimumBytes)+
                                        " bytes, available local memory estimate "+std::to_string(budget));
        fresh->sinks.resize(plan.targets.size());
        for(size_t i=0;i<plan.targets.size();++i){
            auto& target=plan.targets[i];
            auto& sink=fresh->sinks[i];
            if(const auto& z=target.depth){
                sink.depth=std::make_unique<DepthSink>();
                if(z->transfer!=outputs::Transfer::Alias)
                    sink.depth->storage=vk.arrayImage(z->extent,z->format,z->usage,z->layers);
            }
            if(target.adapter!=outputs::none){
                fresh->routed[target.adapter]=true;
                sink.adapter=target.adapter;
            }
            if(target.adapter==outputs::none&&
               target.transfer!=outputs::Transfer::Alias){
                sink.storage=vk.arrayImage(target.extent,target.format,target.usage,target.layers);
                if(target.transfer==outputs::Transfer::Draw&&!target.drawMask)sink.storage.prepareSlices();
            }
            if(target.transfer==outputs::Transfer::Draw)
                sink.present=presentation(target.format,target.drawMask);
        }
        for(size_t i=0;i<adapters.size();++i)
            ensure(fresh->routed[i]||adapters[i].optional,"Attached target has no output binding");
    }else{
        for(size_t i=0;i<adapters.size();++i){
            const auto& e=endpoints[i];
            const bool projection=i==fresh->projectionAdapter;
            ensure(adapters[i].managed()&&(projection||e.kind==TargetKind::Window)&&
                   e.layers==(projection?cameraViews:1u)&&(e.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
                   "Additional acquired images require explicit output bindings");
            if(projection){
                ensure(e.projections.size()==cameraViews,"Native projection count mismatch");
                for(uint32_t j=0;j<cameraViews;++j)ensure(e.projections[j]==j,"Native projection order mismatch");
            }
            fresh->routed[i]=true;
        }
        ensure(!consumers.front().writer||consumers.size()==1,"Cannot detach active writers during a take");
        // A project without explicit routes uses the default stereo batch.
        // It shares all physical resources and scheduling with typed plans.
        static_assert(cameraViews>=1&&cameraViews<=shaderWidth&&cameraViews<=32);
        ensure(cameraViews==1||cameraViews<=vk.maxMultiviewViewCount,"Native camera exceeds Multiview capacity");
        auto& p=plan.pipelines.emplace_back();
        p.name="Stereo";p.extent=size;p.samples=VkSampleCountFlagBits(graph.samples);
        p.needsDisplay=true;p.batches={0};
        auto& batch=plan.batches.emplace_back();
        batch.pipeline=0;
        batch.mask=cameraViews==1?0u:~0u>>(32-cameraViews);
        batch.views.resize(cameraViews);
        std::iota(batch.views.begin(),batch.views.end(),0u);
        if(xrViews)plan.predicted=outputs::bit(0);
        plan.phases={{0}};
        fresh->minimumBytes=minimumViewBytes(*fresh);
    }
    if(fresh->compute.execution)fresh->compute.projections=fresh->compute.execution->projections(plan);
    auto& pipes=fresh->common;
    pipes.skin=programs.compute("skin");
    if(!pressureFolder.empty())
        pipes.skinPressure=bridge::ScenePrograms(pipelines,pressureFolder).compute("skinPressure");
    pipes.water=programs.compute("liquidSurface");
    pipes.shadow=programs.raster("shadowVertex","shadowDepth",VK_FORMAT_UNDEFINED,true,0);
    if(!graph.outputs){
        for(size_t i=0;i<endpoints.size();++i){
            const auto mask=i==fresh->projectionAdapter?plan.batches[0].mask:0u;
            fresh->native.push_back(presentation(endpoints[i].format,mask));
        }
    }
    prepareTargets(*fresh,programs);
    fresh->ownedBytes=allocatedViewBytes(*fresh);
    pending=std::move(fresh);
}
void SceneRenderer::Impl::prepareTargets(RenderSet& next,const bridge::ScenePrograms& programs){
    auto& plan=next.plan;
    next.batches.resize(plan.batches.size());
    next.resources.resize(plan.batches.size());
    std::map<std::pair<uint32_t,VkSampleCountFlagBits>,RasterPrograms> shaders;
    constexpr auto color=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    constexpr auto depth=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    for(size_t i=0;i<plan.batches.size();++i){
        auto& b=next.batches[i];
        auto& batch=plan.batches[i];
        auto& p=plan.pipelines[batch.pipeline];
        auto extent=p.extent;
        auto layers=uint32_t(batch.views.size());
        auto mask=batch.mask;
        // The same view buffer can acquire a projection reader on an edit.
        // No additional storage, descriptor or copy for an unused projection.
        constexpr auto settingsUsage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|
                                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        b.mask=mask;
        if(next.explicitPlan())for(uint32_t lane=0;lane<layers;++lane){
            auto index=batch.views[lane];
            const auto& view=p.views[index];
            if(view.source!=wire::ViewSource::Camera)continue;
            auto rig=Camera::from(*view.camera);
            if(view.index==outputs::none)rig.ipd=0;
            if(!b.fixedCameras)b.fixedCameras=std::make_unique<std::array<StereoView,shaderWidth>>();
            (*b.fixedCameras)[lane]=rig.views(float(extent.width)/extent.height);
        }
        auto& raster=shaders[{mask,p.samples}];
        if(!raster.scene){
            raster.scene=programs.raster("surfaceVertex","surfacePixel",Hdr,true,mask,p.samples);
            raster.grid=programs.raster("surfaceGrid","surfacePixel",Hdr,true,mask,p.samples);
        }
        if(p.needsDisplay&&!raster.develop)
            raster.develop=programs.raster("fullscreen","develop",Ldr,false,mask);
        if(!p.materials.empty()&&!raster.emission)
            raster.emission=programs.raster("emissionVertex","emissionPixel",Hdr,true,mask,p.samples);
        b.programs=raster;
        b.coverage=Coverage::create(vk,extent,p.samples,layers);
        std::array<Image*,Frames> sources;
        for(size_t slot=0;slot<Frames;++slot){
            auto& v=b.slots[slot];
            v.settings=vk.buffer(sizeof(ExtendedScene),settingsUsage,true);
            // A deferred camera copies the complete reflected block in
            // one immutable transfer. A normal update can omit the tail
            // for unmounted lights and unfiltered views. Initialize those
            // bytes once on eligible slots, outside presentation work.
            if(!plan.streams.empty()){
                constexpr std::array<std::byte,sizeof(ExtendedScene)-sizeof(SceneData)> tail{};
                v.settings.write(tail.data(),tail.size(),sizeof(SceneData));
            }
            v.hdr=vk.arrayImage(extent,Hdr,color,layers);
            v.depth=vk.arrayImage(extent,Depth,depth,layers);
            sources[slot]=&v.hdr;
        }
        if(p.needsDisplay)for(auto& im:b.display)im=vk.arrayImage(extent,Ldr,color|VK_IMAGE_USAGE_TRANSFER_DST_BIT,layers);
        b.algorithm=next.graph.localAlgorithm(batch.pipeline);
        const auto& algorithm=b.algorithm?*b.algorithm:static_cast<const RasterAlgorithm&>(next.graph);
        if(algorithm.filters){
            b.filters=std::make_unique<Filters>(vk,algorithm.filters);
            b.filters->initialize([&](const auto& name,VkFormat fmt){
                return programs.raster("fullscreen",name,fmt,false,mask);
            });
            b.filters->targets(sources);
        }
    }
    // Producers may come after consumers in the serialized plan. Bind only
    // after all arrays are created, before the first slot can be submitted.
    if(!plan.materialImages.empty()){
        next.materials=std::make_unique<StageMaterials>();
        auto& images=next.materials->images;
        images.resize(next.batches.size());
        for(auto i:plan.materialImages)for(size_t slot=0;slot<Frames;++slot){
            images[i][slot]=bridge::arrayImage(next.batches[i].slots[slot].hdr,next.generation);
        }
    }
}
void SceneRenderer::Impl::history(RenderSet& next){
    vk.immediate([&](VkCommandBuffer cmd){
        for(size_t i=0;i<next.batches.size();++i){
            auto& b=next.batches[i];
            auto& batch=next.plan.batches[i];
            auto& p=next.plan.pipelines[batch.pipeline];
            if(!p.needsDisplay)continue;
            const bool canResume=active&&active->explicitPlan()&&next.explicitPlan()&&!invalidate&&
                                 active->root==next.root;
            auto& dst=b.display[1];
            dst.to(cmd,CopyDst);
            auto clear=[&](uint32_t lane,uint32_t count){
                VkClearColorValue blank{};
                VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,lane,count};
                vkCmdClearColorImage(cmd,dst.handle,CopyDst,&blank,1,&range);
            };
            // A moved or inserted sibling never invalidates a retained lane.
            // A second reconfiguration can occur before the next presentation.
            b.historyMask=0;
            if(!canResume)clear(0,dst.layers);
            else for(auto index:batch.views){
                auto& view=p.views[index];
                const auto prev=view.previous;
                if(prev.batch==outputs::none||
                   !(active->batches[prev.batch].historyMask&(1u<<prev.lane))||
                   !next.graph.algorithm(batch.pipeline).equivalent(
                       active->graph.algorithm(active->plan.batches[prev.batch].pipeline))){
                    clear(view.where.lane,1);
                    continue;
                }
                auto& old=active->batches[prev.batch];
                auto& src=old.display[old.next^1];
                src.to(cmd,CopySrc);
                VkImageCopy cp{{VK_IMAGE_ASPECT_COLOR_BIT,0,prev.lane,1},{},
                               {VK_IMAGE_ASPECT_COLOR_BIT,0,view.where.lane,1},{},
                               {p.extent.width,p.extent.height,1}};
                vkCmdCopyImage(cmd,src.handle,CopySrc,dst.handle,CopyDst,1,&cp);
                b.historyMask|=1u<<view.where.lane;
                next.historyBytes+=uint64_t(p.extent.width)*p.extent.height*4;
            }
            dst.to(cmd,Sampling);
        }
    },active,pending);
}
void SceneRenderer::Impl::activate(){
    if(!pending)return;
    // A shader-only edit has no asset installation step. Validate before
    // retiring the live generation or changing any history.
    if(auto* m=pending->materials.get();m&&m->ranges.empty())
        m->ranges=m->resolve(pending->plan,stageIndex);
    preparedTicket=0;
    if(active)drain();
    const auto phases=uint32_t(pending->plan.phases.size());
    // Reserve the optional compute timestamp even if playback starts
    // without a compute plan. Rebinding never replaces live query pools.
    const auto queryCount=QueryN+3*(phases-1)+1;
    for(auto& f:frame){
        f.ranges.reserve(phases);
        if(!vk.timestampBits)continue;
        // Keep the high water mark so a rejected candidate can always resume
        // the previous plan. Rebinding routes cannot change a target mask.
        auto layout=f.clockLayout;
        for(const auto& b:pending->plan.batches)layout.includeMask(b.mask);
        for(const auto& t:pending->plan.targets)layout.includeMask(t.drawMask);
        if(f.ticks.size()>=queryCount&&layout.queries(1)==f.clockLayout.queries(1))continue;
        const auto count=std::max(queryCount,uint32_t(f.ticks.size()));
        VkQueryPoolCreateInfo qs{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qs.queryType=VK_QUERY_TYPE_TIMESTAMP;qs.queryCount=layout.queries(count);
        VkQueryPool next{};
        f.ticks.reserve(count);
        f.queryStorage.resize(layout.scratch(count));
        STUDIO_VK(vkCreateQueryPool(vk.dev,&qs,nullptr,&next));
        if(f.times)vkDestroyQueryPool(vk.dev,f.times,nullptr);
        f.times=next;f.ticks.resize(count);f.clockLayout=layout;
    }
    const size_t count=std::max<size_t>(1,pending->plan.streams.size());
    // Consumers outlive render sets. Keep queue, pause and readback state
    // whenever a target is rebound without replacing its owner.
    if(count!=consumers.size()){
        ensure(!queued()&&!frozen.stats.live,"Retire the previous output set before resizing");
        StreamOutputs replacement(count);
        history(*pending);
        consumers.swap(replacement);
    }else history(*pending);
    pending->peakBytes=pending->ownedBytes+(active?active->ownedBytes:0);
    active=std::move(pending);
    if(traceGraph)std::printf("gpu_view_memory minimum=%llu allocated=%llu overlap=%llu history_remap=%llu\n",
        (unsigned long long)active->minimumBytes,(unsigned long long)active->ownedBytes,
        (unsigned long long)active->peakBytes,(unsigned long long)active->historyBytes);
    invalidate=false;
    for(auto& b:active->batches){
        if(b.filters)b.filters->report();
        auto& coverage=b.coverage;
        std::printf("raster_samples=%u depth_resolve=%s\n",uint32_t(coverage.samples),
            coverage.depthMode==VK_RESOLVE_MODE_MIN_BIT?"min":coverage.samples==VK_SAMPLE_COUNT_1_BIT?"native":"first");
    }
}
