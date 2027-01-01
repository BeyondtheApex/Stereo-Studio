    using gpu::Id;using gpu::Use;using gpu::Owner;using gpu::Kind;
    auto& g=scheduler;
    auto start=traceGraph?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
    g.reset();
    auto boundary=[&](uint32_t query){
        if(f.times)g.cut("Timestamp",[&,query](VkCommandBuffer){stamp(query);});
    };
    auto& dyn=s.dynamics;
    auto& pose=s.gpu;
    bridge::PhysicsImports currentPhysics(g,s.simulation);
    bridge::PhysicsImports previousPhysics(g,s.previous);
    bridge::PhysicsPresentation presented{};
    uint32_t nextQuery=1;
    f.sampled=false;
    if(s.previous&&active->sampler){
        presented=active->sampler->schedule(g,slot,previousPhysics,currentPhysics);
        f.sampled=presented.groups()!=0;
        if(f.sampled)boundary(nextQuery++);
        if(traceGraph)std::printf("gpu_sampling frame=%llu groups=%u descriptors=%u\n",
            static_cast<unsigned long long>(s.version),presented.groups(),presented.descriptorUpdates());
    }
    auto external=[&](const char* label,uint32_t channel,gpu::BufferView range)->Id{
        if(!range.handle)return {};
        if(presented.at(channel))return presented[channel];
        return currentPhysics.channel(label,channel,range);
    };
    auto& surfaces=*active;
    auto& pipes=surfaces.common;
    auto& primary=surfaces.batches.front().slots[slot];
    const auto settings=gpu::bind(g,"Scene",primary.settings,Owner::Upload);
    auto settingsOf=[&](uint32_t index){
        if(!index)return settings;
        auto& batch=surfaces.batches[index];
        // Both views of a group and their later raster pass share one import.
        if(batch.settings.epoch!=settings.epoch)
            batch.settings=gpu::bind(g,"Scene",batch.slots[slot].settings,Owner::Upload);
        return batch.settings;
    };
    const auto skinned=gpu::bind(g,"Dynamic vertices",f.skinned);
    const auto shadow=gpu::bind(g,"Sun depth",f.shadow);
    const auto solved=external("Rigid poses",PhysicsSample::Pose,{pose.buffer,0,pose.bytes});
    const bool water=s.waterVertices()!=0;
    const bool soft=s.padVertices()!=0;
    auto bindUse=[&](Id id,Use use){if(id)bindings.push_back({id,use});};
    auto skinBuffer=[&](const char* name,Buffer& b,Owner owner=Owner::Static){
        if(b.handle)bindUse(gpu::bind(g,name,b,owner),Use::StorageRead);
    };
    const auto& animation=f.animationUpload;
    const bool computedPalette=geometry&&!surfaces.compute.palettes.empty();
    const bool basePalette=!computedPalette||surfaces.compute.sources.palette;
    ensure(animation.displayVersion==s.version&&animation.paletteAllocation==(basePalette?f.joints.identity:0)&&
           animation.weightAllocation==f.weights.identity&&animation.palette.bytes()==f.joints.bytes&&
           animation.weightBytes<=f.weights.bytes,"Mismatched animation upload");
    const auto palette=basePalette?gpu::bind(g,"Joints",f.joints,Owner::Upload):Id{};
    auto weights=animation.weightBytes?gpu::bind(g,"Shape weights",f.weights,Owner::Upload):Id{};
    stamp(0);
    if(geometry){
        const bridge::PhysicsBindings channels(currentPhysics,presented,previousPhysics,s.version);
        for(auto& input:surfaces.compute.projections)input.matrix.resource=settingsOf(input.batch);
        auto morphs=weights;
        if(surfaces.compute.sources.morphs&&!animation.morphs.count)
            morphs=gpu::bind(g,"Empty morphs",zero,Owner::Static);
        sources.publish(g,surfaces.compute.sources,channels,animation,s.version,palette,morphs);
        geometry->add(g,slot,false,&sources.catalog,surfaces.compute.projections,[&](gpu::Resources& pool){
            if(!surfaces.compute.records.empty())surfaces.compute.records.publish(g,sources.catalog,slot,&pool);
        });
        boundary(nextQuery++);
    }
    bindings={{settings,Use::Uniform},{skinned,Use::StorageWrite}};
    skinBuffer("Rest vertices",rest);
    if(computedPalette){
        const auto input=geometry->palette(slot);
        const auto& descriptor=surfaces.compute.palettes[slot];
        const auto v=g.resolve(input);
        ensure(v.handle==descriptor.buffer&&v.offset==descriptor.offset&&v.bytes==descriptor.range,
               "Computed palette slot changed during recording");
        bindings.push_back(input);
        if(traceGraph)std::printf("gpu_palette frame=%llu joints=%u base_upload=%llu\n",
            static_cast<unsigned long long>(s.version),animation.palette.count,
            static_cast<unsigned long long>(basePalette?animation.palette.bytes():0));
    }else bindUse(palette,Use::StorageRead);
    bindUse(weights,Use::StorageRead);
    skinBuffer("Shape ranges",morphRanges);skinBuffer("Shape deltas",morphDeltas);
    skinBuffer("Corrected skin",correctedSkin);skinBuffer("Skin groups",skinGroups);
    g.task("Skin",Kind::Compute,bindings,[&](VkCommandBuffer cmd){
        marker(cmd,"Skin",.38f,.78f,.69f);
        f.commands.dispatch(s.pressure?pipes.skinPressure:pipes.skin,primary.args,{{skinLayout.groups,1,1}});
        endMark(cmd);
    });
    Id height;
    if(water){
        auto liquid=external("Fluid particles",PhysicsSample::Fluid,{dyn.fluid.buffer,dyn.fluid.offset,dyn.fluid.range});
        height=gpu::bind(g,"Fluid geometry",f.height);
        g.task("Fluid surface",Kind::Compute,{{settings,Use::Uniform},{liquid,Use::StorageRead},{height,Use::StorageWrite}},
            [&](VkCommandBuffer cmd){
                marker(cmd,"Fluid surface",.38f,.78f,.69f);
                f.commands.dispatch(pipes.water,primary.args,{{6,6,1}});endMark(cmd);
            });
    }
    boundary(nextQuery++);
    bindings={{settings,Use::Uniform},{skinned,Use::Vertex},{gpu::bind(g,"Mesh indices",*surfaceData->indices,Owner::Static),Use::Index}};
    bindUse(solved,Use::StorageRead);
    if(stageData->indexCount){
        bindUse(gpu::bind(g,"Stage vertices",stageData->vertices,Owner::Static),Use::Vertex);
        bindUse(gpu::bind(g,"Stage indices",stageData->indices,Owner::Static),Use::Index);
    }
    if(geometry&&surfaces.compute.draws)geometry->graphics(slot,bindings);
    const auto textureStart=bindings.size();
    for(const auto& entry:surfaceData->textures)bindUse(gpu::bind(g,"Material",*entry.image,Owner::Static),Use::Sample);
    const auto phases=plan.active(demand,surfaces.selection);
    // One shadow producer, even with several algorithms. Dormant camera
    // branches must not request work on ordinary display frames.
    bool shadowNeeded=s.shadows&&!phases.empty();
    if(surfaces.graph.algorithms){
        shadowNeeded=std::ranges::any_of(phases,[&](const auto& indices){
            return std::ranges::any_of(indices,[&](uint32_t index){
                auto* local=surfaces.batches[index].algorithm;
                return local?local->shadows:s.shadows;
            });
        });
    }
    if(frozenFrame.replay&&frozenFrame.replay->info.next!=FrozenStage::Readback)
        frozenFrame.replay->assets(*this,std::span(bindings).subspan(textureStart));
    if(shadowNeeded){
        bindings.push_back({shadow,Use::Depth});
        g.task("Shadow",Kind::Graphics,bindings,[&](VkCommandBuffer cmd){
            marker(cmd,"Shared shadow",.9f,.66f,.39f);models(f,s,0,true);endMark(cmd);
        });
        bindings.pop_back();
    }
    boundary(nextQuery++);
    bindUse(shadow,shadowNeeded?Use::Sample:Use::InactiveSample);
    bindUse(height,Use::StorageRead);
    if(soft)bindUse(external("FEM pad",PhysicsSample::Pad,{dyn.pad.buffer,dyn.pad.offset,dyn.pad.range}),Use::StorageRead);
    auto* captures=consumers.front().writer;
    #include "ViewPasses.inl"
    if(!frozenFrame.writes.empty()){
        bridge::PhysicsBindings inputs(currentPhysics,presented,previousPhysics,s.version);
        for(auto& write:frozenFrame.writes)
            write.job->capture(g,s,inputs,settingsOf,skinned,height,geometry);
        boundary(nextQuery++);
    }
    if(frozenFrame.replay){
        frozenFrame.replay->render(*this,f,request.replay.destination,request.replay.depth,frozenFrame.end);
        boundary(nextQuery++);
    }
    // A second plane follows the identical target routes. Materialize it
    // only for a native read or a shutter anchor, never for adjacent taps.
    struct RoutedDepth {
        Id id{};
        Image* image{};
        CaptureVulkanDepth projection{};
        bool read{};
    };
    auto readTarget=[&](uint32_t index,bool anchor=false){
        auto& sink=surfaces.sinks[index];
        const auto& target=plan.targets[index];
        RoutedDepth result;
        auto bindDepth=[&]{
            if(result.id)return;
            const auto& plane=*target.depth;
            auto& zSink=*sink.depth;
            const bool alias=plane.transfer==outputs::Transfer::Alias;
            result.image=alias?&surfaces.batches[plane.aliasBatch].slots[slot].depth:&zSink.storage;
            auto dst=alias?Id{}:gpu::bind(g,plane.name.c_str(),*result.image,Owner::History);
            result.id=zSink.routes.schedule(g,plane,surfaces.resources,dst,f.routes,{});
        };
        if(anchor&&target.depth){
            bindDepth();
            result.projection=surfaces.projection(target,slot);
        }
        for(auto& read:request.outputs)if(read.target==index){
            result.read=true;
            f.readbackBytes+=gpu::readPixels(g,vk,sink.result,*read.destination,"Bound output");
            if(read.depth){
                bindDepth();
                f.readbackBytes+=gpu::readPixels(g,vk,result.id,*read.depth,"Bound depth");
            }
        }
        return result;
    };
    if(!request.exposure.empty()){
        #include "ExposureRoutes.inl"
        boundary(nextQuery++);
    }
    if(request.photo&&captures&&f.readback){
        f.readbackBytes+=gpu::readPixels(g,vk,photo,f.readback->colorBuffer(),"Raw color");
        if(request.depth)f.readbackBytes+=gpu::readPixels(g,vk,z,f.readback->depthBuffer(),"Raw depth");
    }
    if(request.still)f.readbackBytes+=gpu::readPixels(g,vk,screenImage,f.readDisplay,"Stereo PNG");
    boundary(nextQuery++);
    #include "OutputPasses.inl"
    g.compile();
    auto ready=traceGraph?std::chrono::steady_clock::now():start;
    const auto graphGeneration=g.record(cmd);
    stamp(nextQuery++);
    if(traceGraph){
        const auto& t=g.stats();
        auto elapsed=[](auto begin,auto end){return std::chrono::duration<double,std::micro>(end-begin).count();};
        std::printf("gpu_schedule frame=%llu prime=%d tasks=%u resources=%u batches=%u buffers=%u images=%u builds=%llu hits=%llu plans=%llu prepare_us=%.3f record_us=%.3f\n",
            (unsigned long long)f.serial,int(prime),t.tasks,t.resources,t.batches,t.bufferBarriers,t.imageBarriers,
            (unsigned long long)t.compilations,(unsigned long long)t.cacheHits,(unsigned long long)t.cacheEntries,
            elapsed(start,ready),elapsed(ready,std::chrono::steady_clock::now()));
    }
