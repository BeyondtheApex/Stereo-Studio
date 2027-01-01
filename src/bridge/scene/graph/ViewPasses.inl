    const auto worldResources=bindings.size();
    f.batches=0;f.views=0;f.routes={};f.filterDraws=0;
    if(request.photo&&captures)f.readback=consumers.front().ring.acquire(*captures,vk,size,request.depth);
    f.ranges.resize(phases.size());
    if(phases.size()>1)sharedBindings=bindings;
    for(size_t phase=0;phase<phases.size();++phase){
        auto& indices=phases[phase];
        f.batches+=uint32_t(indices.size());
        auto& range=f.ranges[phase];
        if(phase){
            bindings=sharedBindings;
            // The callback marks a phase boundary. The execution
            // dependency also orders unrelated graphics on the device.
            g.cut("Pipeline predecessor",[](VkCommandBuffer cmd){
                VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                b.srcStageMask=b.dstStageMask=VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
                VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                info.memoryBarrierCount=1;info.pMemoryBarriers=&b;
                vkCmdPipelineBarrier2(cmd,&info);
            });
        }
        for(auto index:indices){
            auto& b=surfaces.batches[index];
            auto& v=b.slots[slot];
            auto& spec=surfaces.plan.batches[index];
            auto& images=surfaces.resources[index];
            images={};
            f.views+=uint32_t(spec.views.size());
            b.settings=settingsOf(index);
            images.linear=gpu::bind(g,"Linear scene",v.hdr);
            images.depth=gpu::bind(g,"Scene depth",v.depth);
            bindings.resize(worldResources);
            bindings.front().resource=b.settings;
            bindUse(images.linear,Use::Color);bindUse(images.depth,Use::Depth);
            for(auto source:surfaces.plan.pipelines[spec.pipeline].sampledBatches){
                const auto id=surfaces.resources[source].linear;
                ensure(id&&id.epoch==settings.epoch,"Material source was not rendered in this sample");
                bindUse(id,Use::Sample);
            }
            b.coverage.bind(g,bindings);
            g.task(spec.mask?"Multiview PBR":"Mono PBR",Kind::Graphics,bindings,[&,index](VkCommandBuffer cmd){
                marker(cmd,"Scene",.37f,.57f,.91f);models(f,s,index,false);endMark(cmd);
            });
        }
        range.scene=nextQuery;boundary(nextQuery++);
        bool anyFilter=false;
        for(auto index:indices){
            auto& b=surfaces.batches[index];
            auto& v=b.slots[slot];
            auto& images=surfaces.resources[index];
            b.photo=b.styled=images.linear;
            if(!b.filters)continue;
            auto& filters=*b.filters;
            auto& pipeline=surfaces.plan.pipelines[surfaces.plan.batches[index].pipeline];
            uint32_t wanted=!request.offscreenSample&&pipeline.needsDisplay?ForDisplay:0u;
            if(!index&&((plan.streams.empty()&&!request.exposure.empty())||(request.photo&&f.readback)))wanted|=ForCapture;
            auto& intermediates=b.scratch;
            intermediates.assign(filters.images.size()+1,Id{});intermediates[0]=images.linear;
            for(size_t i=0;i<filters.passes.size();++i){
                auto& step=filters.plan->steps[i];
                if(!(step.use&wanted))continue;
                auto& out=intermediates.at(step.output);
                if(!out)out=gpu::bind(g,step.kernel.c_str(),filters.image(v.hdr,step.output),Owner::History);
                bindings={{b.settings,Use::Uniform},{images.depth,Use::Sample},{out,Use::Color}};
                for(size_t j=0;j<step.inputs.size();++j){
                    auto input=step.inputs[j];
                    if(std::find(step.inputs.begin(),step.inputs.begin()+j,input)==step.inputs.begin()+j)
                        bindings.push_back({intermediates.at(input),Use::Sample});
                }
                g.task(step.kernel.c_str(),Kind::Graphics,bindings,[&,i,index](VkCommandBuffer){
                    filter(f,surfaces.batches[index],slot,i);
                });
                anyFilter=true;
            }
            b.photo=intermediates.at(filters.plan->capture);
            b.styled=intermediates.at(filters.plan->display);
        }
        range.filtered=anyFilter?nextQuery:range.scene;
        if(anyFilter)boundary(nextQuery++);
        if(!request.offscreenSample)for(auto index:indices){
            auto& spec=surfaces.plan.batches[index];
            if(!surfaces.plan.pipelines[spec.pipeline].needsDisplay)continue;
            auto& b=surfaces.batches[index];
            auto& images=surfaces.resources[index];
            images.display=gpu::bind(g,"Display",b.display[b.next],Owner::History);
            auto history=gpu::bind(g,"Previous display",b.display[b.next^1],Owner::History);
            g.task("Develop",Kind::Graphics,{{b.settings,Use::Uniform},{b.styled,Use::Sample},{images.depth,Use::Sample},
                {history,Use::Sample},{images.display,Use::Color}},[&,index](VkCommandBuffer cmd){
                    auto& batch=surfaces.batches[index];
                    marker(cmd,"Color and style",.78f,.51f,.87f);
                    beginPass(cmd,&batch.display[batch.next],nullptr,surfaces.plan.batches[index].mask);
                    Params constants{};
                    constants.base.x=batch.slots[slot].historyMix;
                    constants.flags.w=batch.historyMask;
                    bridge::bindScene(f.commands,batch.programs.develop,batch.slots[slot].args,constants);
                    render::Draw{3}.record(cmd);++f.draws;
                    Rendering::end(cmd);endMark(cmd);
                });
        }
        range.post=nextQuery;boundary(nextQuery++);
    }
    auto& first=surfaces.batches.front();
    auto& radiance=first.filters?first.filters->capture(primary.hdr):primary.hdr;
    auto& monitor=first.display[first.next];
    const auto photo=first.photo,z=surfaces.resources.front().depth,screenImage=surfaces.resources.front().display;
