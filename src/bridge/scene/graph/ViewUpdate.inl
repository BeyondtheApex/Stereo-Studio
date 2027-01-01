    using wire::ViewSource;
    const PredictedViews* projections=nullptr;
    if(!prime){
        ensure(acquired.size()==(filesOnly?0u:manual),"A target was not acquired");
        f.waits.clear();f.signals.clear();
        size_t input=0;
        for(size_t a=0;a<adapters.size();++a){
            const auto& adapter=adapters[a];
            auto& entry=f.outputs[a];
            f.acquiredImages[a]={};
            if(filesOnly){entry={};continue;}
            if(!adapter.managed())entry=acquired[input++];
            else entry.version=s.version;
            if(adapter.disabled||!set.routed[a]){
                ensure(!entry.image,"An inactive endpoint supplied an image");
                continue;
            }
            if(!entry.image&&adapter.optional){
                ensure(!entry.projections&&!entry.ready&&!entry.complete,"Signals without an acquired output");
                continue;
            }
            const auto& e=set.endpoints[a];
            if(entry.image&&adapter.ops&&adapter.ops->current)
                ensure(adapter.ops->current(adapter.owner,entry),"Output changed before preparation");
            ensure(entry.version==s.version&&entry.image&&entry.image->handle,"Stale or interrupted target acquisition");
            auto& im=*entry.image;
            for(const auto& prior:frame)if(prior.pending){
                if(adapter.synchronizedReuse&&prior.acquiredImages[a]==im.handle)continue;
                ensure(std::ranges::find(prior.acquiredImages,im.handle)==prior.acquiredImages.end(),
                       "Acquired image still belongs to an in-flight frame");
            }
            for(size_t j=0;j<a;++j)ensure(f.acquiredImages[j]!=im.handle,"Duplicate acquired image");
            f.acquiredImages[a]=im.handle;
            ensure(im.device==vk.dev&&im.samples==VK_SAMPLE_COUNT_1_BIT&&im.mips==1&&(im.usage&e.usage)==e.usage&&
                   e.layers==im.layers&&e.format==im.format&&outputs::same(e.extent,im.extent),
                   "Acquired target no longer matches its negotiated description");
            if(entry.ready){
                ensure(entry.waitStages,"Missing output wait stage");
                f.waits.push_back({VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,nullptr,entry.ready,0,entry.waitStages});
            }
            if(entry.complete)
                f.signals.push_back({VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,nullptr,entry.complete,0,
                                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT});
            switch(entry.finalLayout){
            case VK_IMAGE_LAYOUT_UNDEFINED:break;
            case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
                ensure(entry.ready&&entry.complete,"Presentation needs two binary signals");break;
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
                ensure(im.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,"Output lacks color usage");break;
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
                ensure(im.usage&VK_IMAGE_USAGE_SAMPLED_BIT,"Output lacks sample usage");break;
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
                ensure(im.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT,"Output lacks transfer usage");break;
            default:throw std::invalid_argument("Unsupported final output layout");
            }
            ensure((a==set.projectionAdapter)==entry.projections.has_value(),"Unexpected projection metadata");
            if(a==set.projectionAdapter){
                projections=&*entry.projections;
                ensure(projections->vp.size()==e.projections.size()&&projections->eyes.size()==projections->vp.size()&&
                       projections->predictedTimeNs>0&&projections->nearPlane>0&&projections->farPlane>projections->nearPlane&&std::isfinite(projections->farPlane),
                       "Invalid projection sample");
                for(size_t i=0;i<projections->vp.size();++i){
                    auto finite=[](auto vec){
                        for(int n=0;n<vec.length();++n)if(!std::isfinite(vec[n]))return false;
                        return true;
                    };
                    ensure(finite(projections->eyes[i]),"Non-finite projection eye");
                    for(int col=0;col<4;++col)ensure(finite(projections->vp[i][col]),"Non-finite projection matrix");
                }
            }
        }
        for(uint32_t i=0;i<set.sinks.size();++i){
            auto& sink=set.sinks[i];
            if(sink.adapter==outputs::none)continue;
            sink.acquired=f.outputs[sink.adapter].image;
            if(sink.acquired&&sink.present&&!set.plan.targets[i].drawMask)sink.acquired->prepareSlices();
        }
    }
    for(uint32_t i=0;i<set.batches.size();++i){
        auto& b=set.batches[i];
        auto& v=b.slots[slot];
        auto& batch=set.plan.batches[i];
        auto& pipeline=set.plan.pipelines[batch.pipeline];
        const RasterAlgorithm& algorithm=b.algorithm?*b.algorithm:static_cast<const RasterAlgorithm&>(graph);
        c.control.w=float(algorithm.shadows);
        c.flags.w=algorithm.count;
        for(uint32_t j=0;j<algorithm.order.size();++j)c.operations[j/4][j%4]=algorithm.order[j];
        const size_t settingsBytes=mounted?sizeof(extended):b.filters?offsetof(ExtendedScene,lightParents):sizeof(c);
        auto extent=pipeline.extent;
        const float aspect=float(extent.width)/extent.height;
        const bool blend=graph.temporal&&b.historyMask&&!invalidate&&!s.resetHistory;
        v.historyMix=blend?look.history:0.f;
        // The develop draw owns its history weight and per-lane validity.
        c.info={float(extent.width),float(extent.height),0.f,graph.effectStrength};
        std::optional<StereoView> dynamicPair;
        for(size_t lane=0;lane<batch.views.size();++lane){
            auto select=[&](const StereoView& camera,uint32_t index){
                c.eyeVP[lane]=camera.vp[index];
                c.eyes[lane]=vec4(camera.eye[index],1);
                c.lens.z=camera.nearPlane;c.lens.w=camera.farPlane;
            };
            auto project=[&](size_t index){
                c.eyeVP[lane]=projections->vp[index];
                c.eyes[lane]=vec4(projections->eyes[index],1);
                c.lens.z=projections->nearPlane;c.lens.w=projections->farPlane;
            };
            if(!set.explicitPlan()){
                if(projections)project(lane);else select(s.views,uint32_t(lane));
            }else{
                auto index=batch.views[lane];
                auto& logical=pipeline.views[index];
                if(logical.source==ViewSource::XR){
                    if(projections)project(logical.index);
                    else select(s.views,prime||filesOnly?0u:logical.index);
                }else{
                    const bool center=logical.index==outputs::none;
                    if(logical.source==ViewSource::Camera){
                        select((*b.fixedCameras)[lane],center?0:logical.index);
                    }else if(center){
                        auto rig=s.sceneCamera.value_or(cfg.camera);
                        rig.ipd=0;select(rig.views(aspect),0);
                    }else if(!projections&&set.projectionAdapter==outputs::none&&outputs::same(extent,size)){
                        select(s.views,logical.index);
                    }else{
                        if(!dynamicPair)dynamicPair=s.sceneCamera.value_or(cfg.camera).views(aspect);
                        select(*dynamicPair,logical.index);
                    }
                }
            }
            if(b.filters)extended.inverseVP[lane]=glm::inverse(c.eyeVP[lane]);
        }
        for(size_t lane=batch.views.size();lane<shaderWidth;++lane){
            c.eyeVP[lane]=mat4(0);c.eyes[lane]=vec4(0);
            if(b.filters)extended.inverseVP[lane]=mat4(0);
        }
        v.clip={c.lens.z,c.lens.w};
        if(!i){f.nearPlane=c.lens.z;f.farPlane=c.lens.w;}
        v.settings.write(&extended,settingsBytes);f.uploadBytes+=settingsBytes;
        descriptors(f,b,v,s,joints);
    }
