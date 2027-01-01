// Immutable GPU draw inputs. This is a cold, explicitly requested operation.
// A queued camera holds neither the live RenderSet nor its presentation slots,
// mutable rigs, simulation publications, rest skin, joints or morph weights.
struct FrozenCamera {
    using Index=gpu::Resources::Index;
    static constexpr auto settingsUsage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    static constexpr auto vertexUsage=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    static constexpr auto heightUsage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    static constexpr auto depthUsage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    VkImageUsageFlags rasterDepth=depthUsage;
    static constexpr auto sunUsage=depthUsage|VK_IMAGE_USAGE_SAMPLED_BIT;
    static constexpr auto colorUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    FrozenTicket ticket{nextGeneration()};
    FrozenInfo info{};
    bool managed{};
    uint32_t limitUs{};
    FrozenStage executing{};
    // A shutter records the union of physical batches referenced by its
    // readers. Keep each reader's immutable routes, clip planes and gap chain.
    // An edit may reorder lanes or change a crop before this job is drawn.
    struct Reader {
        outputs::Target target;
        CaptureVulkanDepth projection;
        DeferredOutput::Gap following;
        uint64_t conversionBytes{};
        uint32_t stream()const noexcept{return target.stream;}
        bool uses(uint32_t batch)const noexcept{
            return std::ranges::any_of(target.routes,[=](const auto& r){return r.source.batch==batch;});
        }
    };
    Reader current;
    std::vector<Reader> readers;
    bool delivered{};
    void describe()noexcept{
        const auto& t=current.target;
        info.stream=t.stream;info.depth=bool(t.depth);
        info.layers=t.layers;info.extent=t.extent;
        info.clip={current.projection.nearPlane,current.projection.farPlane};
        info.secondClip=current.projection.second;
    }
    bool wants(uint32_t stream)const noexcept{
        if(info.stream==stream)return info.next!=FrozenStage::Complete;
        return std::ranges::find(readers,stream,&Reader::stream)!=readers.end();
    }
    DeferredOutput::Gap& gap(uint32_t stream)noexcept{
        if(info.stream==stream)return current.following;
        return std::ranges::find(readers,stream,&Reader::stream)->following;
    }
    void select(uint32_t stream)noexcept{
        if(stream==info.stream)return;
        std::swap(current,*std::ranges::find(readers,stream,&Reader::stream));
        describe();
    }
    bool remove(uint32_t stream)noexcept{
        if(readers.empty())return false;
        if(stream==info.stream){
            current=std::move(readers.back());
            describe();
        }else{
            auto entry=std::ranges::find(readers,stream,&Reader::stream);
            if(entry!=readers.end()-1)*entry=std::move(readers.back());
        }
        readers.pop_back();
        return true;
    }
    template<class F>bool anyReader(F test)const noexcept{
        return test(current)||std::ranges::any_of(readers,test);
    }
    uint64_t conversionBudget()const noexcept{
        auto bytes=current.conversionBytes;
        for(const auto& r:readers)bytes=std::max(bytes,r.conversionBytes);
        return bytes;
    }
    // Batch indices are those of the captured generation. Every pass shares
    // the same skin, simulation, validated GPU draws and shadow image.
    struct Part {
        uint32_t index{},mask{},layers{};
        Index settings{};
        KernelRef scene,grid;
        bridge::SceneParameters args{};
        Coverage coverage;
        Image color,depth;
    };
    std::vector<Part> parts;
    std::vector<outputs::BatchImages> images;
    outputs::Routes colorRoutes,depthRoutes;
    Image convertedColor,convertedDepth;
    std::shared_ptr<const StaticStage> stage;
    std::shared_ptr<StaticSurfaces> surfaces; // only tracked image layouts may change
    KernelRef shadow;
    uint32_t padCount{},waterCount{};
    bool hasShadow{};
    VkExtent2D shadowExtent{},extent{};
    VkSampleCountFlagBits samples{};
    VkDeviceSize uniformBytes{},vertexBytes{},heightBytes{};
    Device& device;
    std::optional<gpu::Resources> pool;
    Index vertices{},heights{};
    std::optional<bridge::FrozenPhysics> physics;
    std::optional<gpu::compute::FrozenGeometry> computed;
    Image sun;
    std::vector<gpu::Binding> bindings;

    FrozenCamera(auto& app,Frame& f,const auto& source,const ReadRequest& request,
                 const outputs::Target& target,std::span<FreezeCamera* const> joined)
        :stage(app.stageData),surfaces(app.surfaceData),device(app.vk),pool(std::in_place,device,1){
        using namespace gpu::allocation;
        auto& program=*app.active;
        const auto& p=program.plan.pipelines[target.routes.front().pipeline];
        extent=p.extent;samples=p.samples;
        const auto& first=program.batches[target.routes.front().source.batch];
        info.id=request.id;info.version=source.version;info.frame=f.serial;info.seconds=request.seconds;
        info.output=request.options;info.timing=request.timing;
        info.program=program.generation;info.stage=stage->generation;info.materials=surfaces->generation;
        info.assetBytes=stage->bytes+surfaces->bytes;
        padCount=source.padVertices();
        waterCount=source.waterVertices();
        hasShadow=first.algorithm?first.algorithm->shadows:source.shadows;
        info.next=hasShadow?FrozenStage::Shadow:FrozenStage::Scene;
        if(hasShadow)shadow=program.common.shadow;
        auto reader=[&](const outputs::Target& t){
            Reader result;
            result.target=t;
            if(t.depth){
                result.projection=program.projection(t,source.slot);
                rasterDepth|=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            }else{
                const auto clip=program.batches[t.routes.front().source.batch].slots[source.slot].clip;
                result.projection={{},clip.nearPlane,clip.farPlane};
            }
            auto conversion=[&](const outputs::Target& plane){
                if(plane.transfer!=outputs::Transfer::Alias)
                    result.conversionBytes+=bytes(device,imageInfo(plane.extent,plane.format,plane.usage,
                                                                  plane.layers,1,VK_SAMPLE_COUNT_1_BIT));
            };
            conversion(t);if(t.depth)conversion(*t.depth);
            return result;
        };
        current=reader(target);
        describe();
        readers.reserve(joined.size());
        for(auto* ask:joined)readers.push_back(reader(program.plan.targets[ask->target]));
        info.storageBytes=conversionBudget();
        info.pipelineCount=uint32_t(bool(shadow))+uint32_t(shadow&&surfaces->shadowCutout);
        uniformBytes=first.slots[source.slot].settings.bytes;
        vertexBytes=f.skinned.bytes;
        auto copied=[&](VkDeviceSize size,VkBufferUsageFlags usage){
            info.copyBytes+=size;
            info.storageBytes+=bytes(device,bufferInfo(size,usage));
        };
        for(auto index:p.batches){
            if(!anyReader([=](const Reader& r){return r.uses(index);}))continue;
            auto& view=program.batches[index];
            // Batches with the same mask and sample count share their
            // raster programs. Count retained kernels once per ticket.
            if(std::ranges::none_of(parts,[&](const Part& old){return old.scene==view.programs.scene;}))
                info.pipelineCount+=1u+bool(padCount||waterCount);
            auto& part=parts.emplace_back();
            part.index=index;part.mask=view.mask;
            part.layers=uint32_t(program.plan.batches[index].views.size());
            part.scene=view.programs.scene;
            if(padCount||waterCount)part.grid=view.programs.grid;
            ++info.batches;info.views+=part.layers;
            // Preserve the complete reflected block, including the unused tail.
            ensure(view.slots[source.slot].settings.bytes==uniformBytes,"Inconsistent frozen view block");
            copied(uniformBytes,settingsUsage);
            auto image=[&](VkFormat format,VkImageUsageFlags usage,VkSampleCountFlagBits n=VK_SAMPLE_COUNT_1_BIT){
                return bytes(device,imageInfo(extent,format,usage,part.layers,1,n));
            };
            info.storageBytes+=image(Depth,rasterDepth)+image(Hdr,colorUsage);
            if(samples!=VK_SAMPLE_COUNT_1_BIT){
                constexpr auto scratch=VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
                info.coverageBytes+=image(Depth,depthUsage|scratch,samples)+
                                    image(Hdr,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|scratch,samples);
            }
        }
        ensure(!parts.empty(),"Missing frozen view batch");
        images.resize(program.batches.size());
        info.storageBytes+=info.coverageBytes;
        copied(vertexBytes,vertexUsage);
        if(waterCount){heightBytes=f.height.bytes;copied(heightBytes,heightUsage);}
        if(source.simulation){
            auto& sample=*source.simulation;
            info.world=sample.world;info.tick=sample.state.tick;info.physicsGeneration=sample.state.generation;
            info.sequence=sample.sequence;info.lowerSequence=source.previous?source.previous->sequence:0;
            for(auto channel:{PhysicsSample::Pose,PhysicsSample::Pad})
                if((channel==PhysicsSample::Pose?bool(source.gpu.buffer):bool(padCount)))
                    copied(sample.buffers[channel].bytes,bridge::FrozenPhysics::usage);
        }
        if(program.compute.draws){
            computed.emplace(device,*pool,*program.compute.execution);
            info.copyBytes+=computed->copyBytes();
            info.storageBytes+=computed->storageBytes();
        }
        shadowExtent=f.shadow.extent;
        info.storageBytes+=bytes(device,imageInfo(shadowExtent,Depth,sunUsage,1,1,VK_SAMPLE_COUNT_1_BIT));
        info.heldBytes=info.assetBytes+info.storageBytes;
    }
    void reportMissing(Capture& camera){
        CaptureFrame missing;
        missing.width=info.extent.width;missing.height=info.extent.height;
        missing.layers=info.layers;missing.eye=info.layers==1?CaptureEye::Mono:CaptureEye::Left;
        missing.id=info.id;missing.version=info.version;missing.timeSeconds=info.seconds;
        missing.outputs=info.output;missing.timing=info.timing;
        camera.skip(missing);
        current.following.report(camera);
    }
    FrozenStage advance(uint32_t stages)const noexcept{
        auto remaining=uint32_t(FrozenStage::Complete)-uint32_t(info.next);
        return FrozenStage(uint32_t(info.next)+std::min(remaining,stages));
    }
    // Called only after the completion of the recorded stage. Once the
    // raster is complete, retain only images still needed by a queued read.
    void trim()noexcept{
        if(info.next==FrozenStage::Scene)shadow.reset();
        if(info.next!=FrozenStage::Readback)return;
        physics.reset();computed.reset();pool.reset();
        stage.reset();surfaces.reset();shadow.reset();
        sun.clear();bindings.clear();convertedColor.clear();convertedDepth.clear();
        info.heldBytes=conversionBudget();
        for(auto& part:parts){
            part.args={};part.scene.reset();part.grid.reset();part.coverage={};
            if(anyReader([&](const Reader& r){return r.uses(part.index);}))
                info.heldBytes+=allocationSize(part.color.allocator,part.color.allocation);
            else part.color.clear();
            if(anyReader([&](const Reader& r){return r.target.depth&&r.uses(part.index);}))
                info.heldBytes+=allocationSize(part.depth.allocator,part.depth.allocation);
            else part.depth.clear();
        }
    }
    void capture(gpu::Graph& g,const auto& source,const bridge::PhysicsBindings& publications,
                 const auto& settingsOf,gpu::Id animated,gpu::Id water,gpu::compute::Execution* geometry){
        using gpu::Owner;
        for(auto& part:parts)
            part.settings=pool->buffer(uniformBytes,settingsUsage,Owner::Static,"Camera uniforms");
        vertices=pool->buffer(vertexBytes,vertexUsage,Owner::Static,"Camera skin");
        if(waterCount)heights=pool->buffer(heightBytes,heightUsage,Owner::Static,"Camera water");
        if(source.gpu.buffer||padCount){
            using Channel=PhysicsSample::Buffer;
            if(source.gpu.buffer&&padCount)physics.emplace(*pool,*source.simulation,
                                                          std::initializer_list<Channel>{Channel::Pose,Channel::Pad});
            else physics.emplace(*pool,*source.simulation,
                                 std::initializer_list<Channel>{source.gpu.buffer?Channel::Pose:Channel::Pad});
        }
        pool->begin(g,0);
        for(auto& part:parts)pool->copy(settingsOf(part.index),pool->bind(part.settings),uniformBytes);
        pool->copy(animated,pool->bind(vertices),vertexBytes);
        if(waterCount)pool->copy(water,pool->bind(heights),heightBytes);
        if(physics)physics->capture(publications,bridge::PhysicsSource::Presented);
        if(computed){
            ensure(geometry,"Missing geometry at exposure");
            computed->capture(g,*pool,*geometry,source.slot);
        }
    }

    void draw(VkCommandBuffer cmd,render::Recorder& commands,VkBuffer animated,Part& part,bool depthOnly,uint32_t& count){
        if(depthOnly)beginPass(cmd,nullptr,&sun);
        else beginPass(cmd,&part.color,&part.depth,part.mask,&part.coverage);
        GeometryDraw d{depthOnly?shadow:part.scene,part.grid,part.args,animated,depthOnly};
        if(computed)d.retained=&*computed;
        if(!depthOnly){d.padCount=padCount;d.waterCount=waterCount;}
        drawGeometry(cmd,commands,*stage,*surfaces,d,count);
    }

    // Reuse this epoch's live asset imports when generations match. The
    // transient binding list is overwritten by display recording below.
    void assets(auto& app,std::span<const gpu::Binding> textures){
        using gpu::Use;using gpu::Owner;
        auto& g=app.scheduler;
        bindings.clear();
        auto mesh=[&](const Buffer& b,Use use){
            for(auto& candidate:app.bindings)
                if(g.resource(candidate.resource).buffer.handle==b.handle){
                    bindings.push_back({candidate.resource,use});return;
                }
            bindings.push_back({gpu::bind(g,"Retained mesh",b,Owner::Static),use});
        };
        mesh(*surfaces->indices,Use::Index);
        if(stage->indexCount){mesh(stage->vertices,Use::Vertex);mesh(stage->indices,Use::Index);}
        if(!textures.empty()&&surfaces==app.surfaceData){
            ensure(textures.size()==surfaces->textures.size(),"Missing camera material input");
            bindings.insert(bindings.end(),textures.begin(),textures.end());
        }else{
            // Both sets are ordered by content. Reuse only identical live
            // allocations: a removed, then reintroduced key can have two.
            size_t index=0;
            std::span<const MaterialImage> live;
            if(!textures.empty())live=app.surfaceData->textures;
            ensure(live.size()==textures.size(),"Inconsistent material bindings");
            for(const auto& entry:surfaces->textures){
                while(index<live.size()&&live[index].key<entry.key)++index;
                if(index<live.size()&&live[index].image==entry.image)bindings.push_back(textures[index]);
                else bindings.push_back({gpu::bind(g,"Retained material",*entry.image,Owner::Static),Use::Sample});
            }
        }
    }
    void render(auto& app,Frame& f,Buffer* result,Buffer* zResult,FrozenStage end){
        using gpu::Use;using gpu::Id;using gpu::Owner;using gpu::Kind;
        auto& g=app.scheduler;
        auto read=[&]{
            ensure(result,"Deferred color unavailable");
            // Use the same copy, crop and GPU scaling path as immediate targets.
            // One conversion pair is sufficient: readers retire in sequence.
            auto plane=[&](const outputs::Target& t,outputs::Routes& routes,Image& storage,Buffer& dst,const char* label){
                Id out;
                if(t.transfer!=outputs::Transfer::Alias){
                    if(!storage.handle)storage=device.arrayImage(t.extent,t.format,t.usage,t.layers);
                    out=gpu::bind(g,t.name.c_str(),storage,Owner::Persistent);
                }
                auto id=routes.schedule(g,t,images,out,f.routes,{});
                f.readbackBytes+=gpu::readPixels(g,device,id,dst,label);
            };
            const auto& target=current.target;
            plane(target,colorRoutes,convertedColor,*result,"Deferred camera");
            if(zResult)plane(*target.depth,depthRoutes,convertedDepth,*zResult,"Deferred Z");
        };
        if(info.next==FrozenStage::Readback){
            for(auto& part:parts)if(current.uses(part.index)){
                auto& image=images[part.index];
                image.linear=gpu::bind(g,"Deferred radiance",part.color,Owner::Persistent);
                if(zResult)image.depth=gpu::bind(g,"Deferred depth",part.depth,Owner::Persistent);
            }
            read();
            return;
        }
        pool->begin(g,0);
        const bool raster=end>FrozenStage::Scene;
        if(!sun.handle)sun=device.image(shadowExtent,Depth,sunUsage);
        auto descriptor=[&](Id id){
            return id?Parameter::buffer(g.resource(id).buffer):Parameter::buffer(app.zero);
        };
        auto physical=[&](PhysicsSample::Buffer channel)->Id{
            if(physics)if(auto p=physics->get(channel)){
                ensure(p->world==info.world&&p->generation==info.physicsGeneration&&
                       p->sequence==info.sequence&&p->lowerSequence==info.lowerSequence&&
                       p->displayVersion==info.version,"Frozen physics and exposure differ");
                return p->id;
            }
            return {};
        };
        const auto animated=pool->bind(vertices);
        const auto height=raster&&waterCount?pool->bind(heights):Id{};
        const auto poses=physical(PhysicsSample::Pose),pad=raster?physical(PhysicsSample::Pad):Id{};
        const auto sunlight=gpu::bind(g,"Deferred shadow",sun,Owner::Persistent);
        bindings.push_back({animated,Use::Vertex});
        if(computed)computed->graphics(*pool,bindings);
        if(poses)bindings.push_back({poses,Use::StorageRead});
        const auto meshBuffer=g.resource(animated).buffer.handle;
        auto view=[&](Part& part){
            const auto uniforms=pool->bind(part.settings);
            bindings.push_back({uniforms,Use::Uniform});
            part.args[ports::world]=descriptor(uniforms);
            part.args[ports::solved]=descriptor(poses);
            part.args[ports::sunMap]=Parameter::image(sun,VK_IMAGE_VIEW_TYPE_2D);
            part.args[ports::pad]=descriptor(pad);
            part.args[ports::heights]=descriptor(height);
        };
        if(info.next==FrozenStage::Shadow){
            auto n=bindings.size();
            view(parts.front());
            bindings.push_back({sunlight,Use::Depth});
            g.task("Deferred shadow",Kind::Graphics,bindings,[this,meshBuffer,&f](VkCommandBuffer cmd){
                draw(cmd,f.commands,meshBuffer,parts.front(),true,f.draws);
            });
            bindings.resize(n);
        }
        if(!raster)return;
        bindings.push_back({sunlight,hasShadow?Use::Sample:Use::InactiveSample});
        if(pad)bindings.push_back({pad,Use::StorageRead});
        if(height)bindings.push_back({height,Use::StorageRead});
        auto shared=bindings.size();
        for(auto& part:parts){
            if(!anyReader([&](const Reader& r){return r.uses(part.index);}))continue;
            bindings.resize(shared);
            view(part);
            if(!part.color.handle)part.color=device.arrayImage(extent,Hdr,colorUsage,part.layers);
            if(!part.depth.handle)part.depth=device.arrayImage(extent,Depth,rasterDepth,part.layers);
            if(samples!=VK_SAMPLE_COUNT_1_BIT&&!part.coverage.color.handle)
                part.coverage=Coverage::create(device,extent,samples,part.layers);
            auto& image=images[part.index];
            image.linear=gpu::bind(g,"Deferred radiance",part.color,Owner::Persistent);
            image.depth=gpu::bind(g,"Deferred depth",part.depth,Owner::Persistent);
            bindings.push_back({image.linear,Use::Color});bindings.push_back({image.depth,Use::Depth});
            part.coverage.bind(g,bindings);
            g.task("Deferred scene",Kind::Graphics,bindings,[this,meshBuffer,&part,&f](VkCommandBuffer cmd){
                draw(cmd,f.commands,meshBuffer,part,false,f.draws);
            });
        }
        if(end==FrozenStage::Complete)read();
    }
};
