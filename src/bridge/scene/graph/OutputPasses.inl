    auto releaseOutput=[&](uint32_t index,Id out,VkImageLayout last){
        const auto& lease=f.outputs[index];
        if(request.desktop&&index==this->primary){
            const auto& image=*lease.image;
            f.desktopSize=image.extent;f.bgra=image.format==VK_FORMAT_B8G8R8A8_UNORM||image.format==VK_FORMAT_B8G8R8A8_SRGB;
            f.readbackBytes+=gpu::readPixels(g,vk,out,f.readDesktop,"Preview PNG");
            g.cut("Before presentation",[](VkCommandBuffer){});
            last=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        }
        if(lease.finalLayout==last||lease.finalLayout==VK_IMAGE_LAYOUT_UNDEFINED)return;
        auto transition=[](VkCommandBuffer){};
        switch(lease.finalLayout){
        case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:g.task("Present",Kind::Copy,{{out,Use::Present}},transition);break;
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:g.task("Release color",Kind::Graphics,{{out,Use::Color}},transition);break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:g.task("Release sampled",Kind::Graphics,{{out,Use::Sample}},transition);break;
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:g.task("Release transfer",Kind::Copy,{{out,Use::CopySrc}},transition);break;
        default:throw std::logic_error("Unvalidated output layout");
        }
    };
    if(!prime&&!surfaces.explicitPlan()){
        for(uint32_t i=0;i<f.outputs.size();++i){
            auto* image=f.outputs[i].image;
            if(!image)continue;
            auto out=gpu::bind(g,"Acquired output",*image,Owner::Output);
            g.task("Native output",Kind::Graphics,{{settings,Use::Uniform},{screenImage,Use::Sample},{out,Use::Color}},
                [&,i](VkCommandBuffer){present(f,slot,i,area);});
            releaseOutput(i,out,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }
    }else if(!prime&&(!request.offscreenSample||selected.any())){
        for(uint32_t i=0;i<surfaces.sinks.size();++i){
            const auto stream=plan.targets[i].stream;
            if(stream!=outputs::none){
                if(!selected.test(stream)||integrated.test(stream))continue;
            }else if(request.offscreenSample)continue;
            auto& sink=surfaces.sinks[i];
            auto& target=surfaces.plan.targets[i];
            const bool external=sink.adapter!=outputs::none;
            if(external&&!sink.acquired)continue;
            Image* image=nullptr;
            Id dst;
            if(target.transfer==outputs::Transfer::Alias){
                auto& batch=surfaces.batches[target.aliasBatch];
                switch(target.routes.front().stage){
                case wire::ImageStage::Display:image=&batch.display[batch.next];break;
                case wire::ImageStage::Linear:image=&batch.slots[slot].hdr;break;
                case wire::ImageStage::Depth:image=&batch.slots[slot].depth;break;
                }
            }else{
                auto owner=Owner::Output;
                if(external)image=sink.acquired;
                else{image=&sink.storage;owner=Owner::History;}
                dst=gpu::bind(g,target.name.c_str(),*image,owner);
            }
            gpu::Record draw;
            if(sink.present){
                sink.acquired=image;
                draw=[&,i](VkCommandBuffer){
                    route(f,slot,i,*surfaces.sinks[i].acquired);
                };
            }
            sink.result=sink.routes.schedule(g,target,surfaces.resources,dst,f.routes,std::move(draw));
            auto layout=sink.present?VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            if(!request.outputs.empty()&&readTarget(i).read)layout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            if(external)releaseOutput(sink.adapter,sink.result,layout);
        }
    }
