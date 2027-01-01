// Reconstruct camera rays independently of vertex shader interpolation,
// intersect the actual box, then bilinearly sample the captured HDR array.
// The comparison includes real occlusion and both logical producer lanes.
struct ScreenReference {
    std::vector<uint8_t> ordinary,depth,source;
    double worst{},total{};
    uint64_t count{},outside{},wrong{},visible{};
    static glm::dvec3 texel(const uint8_t* bytes,size_t i){
        uint16_t px[4];
        std::memcpy(px,bytes+8*i,8);
        return {glm::unpackHalf1x16(px[0]),glm::unpackHalf1x16(px[1]),glm::unpackHalf1x16(px[2])};
    }
    static glm::dvec3 bilinear(const uint8_t* source,double u,double v,int w,int h){
        const double x=std::clamp(u*w-.5,0.,double(w-1));
        const double y=std::clamp(v*h-.5,0.,double(h-1));
        auto ix=int(x),iy=int(y);
        auto row=[&](int j){
            return glm::mix(texel(source,j*w+ix),texel(source,j*w+std::min(ix+1,w-1)),x-ix);
        };
        return glm::mix(row(iy),row(std::min(iy+1,h-1)),y-iy);
    }
    void save(const Fixture& t){
        ensure(!std::memcmp(t.data(0),t.data(3),4*bytes),"Control cameras diverged");
        ordinary.assign(t.data(0),t.data(0)+4*bytes);
        depth.assign(t.data(1),t.data(1)+2*bytes);
        source.assign(t.data(2),t.data(2)+t.readback[2].bytes);
    }
    void verify(const Fixture& t,bool sameSource=true){
        ensure(!std::memcmp(t.data(1),depth.data(),2*bytes),"Material replaced depth or changed visibility");
        const bool unchanged=!std::memcmp(t.data(2),source.data(),source.size());
        ensure(unchanged==sameSource,"Wrong producer frame");
        ensure(std::memcmp(t.data(0),t.data(3),4*bytes),"Two image materials returned the same result");
        const auto& plans=t.eval.graph.outputs->pipelines;
        const auto& camera=plans[2];
        const int w=int(*camera.width),h=int(*camera.height);
        const auto& world=*t.eval.scene.world;
        const auto& object=plans[0].materials->front().object;
        const auto label=std::ranges::find(world.names,object);
        ensure(label!=world.names.end()&&label!=world.names.begin(),"Missing reference geometry");
        const auto& wall=world.instances.at(label-world.names.begin()-1);
        const glm::dvec3 center=wall.center,size=wall.dimensions;
        const double front=center.z+size.z*.5;
        const auto pair=t.eval.scene.camera.views(float(extent.width)/extent.height);
        for(unsigned eye=0;eye<2;++eye){
            const glm::dmat4 vp=pair.vp[eye];
            const auto inv=glm::inverse(vp);
            const glm::dvec3 origin=pair.eye[eye];
            unsigned covered=0;
            for(uint32_t y=0;y<extent.height;++y)for(uint32_t x=0;x<extent.width;++x){
                size_t i=eye*pixels+y*extent.width+x;
                auto near=inv*glm::dvec4{(x+.5)*2/extent.width-1,(y+.5)*2/extent.height-1,0,1};
                auto ray=glm::dvec3(near)/near.w-origin;
                auto hit=origin+ray*((front-origin.z)/ray.z);
                const auto q=vp*glm::dvec4(hit,1.);
                float z{};std::memcpy(&z,depth.data()+i*4,4);
                const double u=.5+(hit.x-center.x)/size.x,v=.5-(hit.y-center.y)/size.y;
                bool exposed=u>=0&&u<=1&&v>=0&&v<=1&&std::abs(q.z/q.w-z)<3.e-7;
                if(exposed){++covered;++visible;}
                for(int k=0;k<2;++k){
                    auto* output=t.data(k?3:0);
                    if(!exposed){
                        if(sameSource&&std::memcmp(ordinary.data()+8*i,output+8*i,8))++outside;
                        continue;
                    }
                    const auto expected=bilinear(t.data(2)+size_t(k)*w*h*8,u,v,w,h);
                    const auto actual=texel(output,i);
                    for(int channel=0;channel<3;++channel){
                        double error=std::abs(expected[channel]-actual[channel]);
                        ensure(std::isfinite(error),"Nonfinite material value");
                        worst=std::max(worst,error);total+=error;++count;
                        // Sampler fractions are device-quantized and the target is FP16.
                        if(error>.012*std::max(1.,expected[channel]))++wrong;
                    }
                }
            }
            ensure(covered>1000,"Reference object not visible in both eyes");
        }
    }
};

void materials(Device& device,const fs::path& root,const fs::path& cases){
    Fixture t(device,root,cases,false);
    ScreenReference ref;
    t.configure("material-base");
    auto control=t.render();ref.save(t);
    t.configure("material-live");
    auto live=t.render();
    ensure(live.views==6&&live.batches==3&&live.phases==2&&live.draws==control.draws+4&&
           live.uploadBytes==control.uploadBytes&&live.readbackBytes==control.readbackBytes&&
           live.attachmentBytes==control.attachmentBytes&&live.routes.aliases==4&&
           !live.routes.copies&&!live.routes.blits,"Material allocated or copied the camera output");
    ref.verify(t);
    const auto image=std::vector<uint8_t>(t.data(0),t.data(0)+4*bytes);
    const auto power=t.eval.scene.light.keyPower;
    std::array<std::vector<uint8_t>,Frames+2> expected;
    for(unsigned n=0;n<expected.size();++n){
        t.eval.scene.light.keyPower=power+float(n+1);
        t.render();ref.verify(t,false);
        expected[n].assign(t.data(0),t.data(0)+4*bytes);
    }
    // Overlap several slots. Only the consumer is read, so a source
    // copy or a frame-late descriptor cannot be concealed by readback.
    std::array<Buffer,Frames> frames;
    std::array<OutputRead,Frames> reads;
    std::array<int,Frames> previousFrame;
    previousFrame.fill(-1);
    unsigned retired=0;
    auto compare=[&](uint32_t slot){
        if(previousFrame[slot]<0)return;
        auto& data=expected[unsigned(previousFrame[slot])];
        frames[slot].invalidate();
        ensure(!std::memcmp(data.data(),frames[slot].mapped,data.size()),"Overlapping material version mismatch");
        ++retired;
    };
    for(unsigned n=0;n<Frames*3+1;++n){
        unsigned sample=n%expected.size();
        t.eval.scene.light.keyPower=power+float(sample+1);
        auto& cfg=t.eval.scene;
        DrawState state{&cfg,cfg.camera.views(16.f/9.f),&t.eval.graph};
        state.sceneCamera=cfg.camera;
        state.version=++t.version;
        const uint32_t slot=uint32_t(t.version%Frames);
        ensure(t.renderer.begin(slot),"In-flight material slot unavailable");
        compare(slot);
        reads[slot]={0,&frames[slot]};
        ReadRequest request;request.version=t.version;request.outputs=std::span(reads).subspan(slot,1);
        t.renderer.draw(t.renderer.prepare(slot,t.cast,state),{},request);
        previousFrame[slot]=int(sample);
    }
    t.renderer.flush();
    for(uint32_t slot=0;slot<Frames;++slot)compare(slot);
    ensure(retired==Frames*3+1,"Lost in-flight material frame");
    t.eval.scene.light.keyPower=power;
    auto rejectEdit=[&](const char* reason,auto change){
        auto next=t.eval.graph;
        auto edit=std::make_shared<wire::OutputPlan>(*next.outputs);
        change(*edit);next.outputs=edit;
        ensure(!t.renderer.rebindOutputs(edit)&&!t.renderer.rebindAlgorithms(next),"Material edit bypassed admission");
        rejects(reason,[&]{t.renderer.prepareShaders(root/"spv",next);t.renderer.finishShaders(true);});
        t.renderer.finishShaders(false);
        t.render();
        ensure(!std::memcmp(t.data(0),image.data(),image.size()),"Rejected edit modified live material");
    };
    rejectEdit("hidden material",[](auto& p){p.pipelines[0].materials->front().object="absent";});
    rejectEdit("linear color",[](auto& p){p.pipelines[2].outputs[0].stage=wire::ImageStage::Depth;});
    rejectEdit("cycle",[](auto& p){p.pipelines[2].after=std::vector<std::string>{"main"};});
    auto previous=t.eval.scene.world;
    auto hidden=std::make_shared<World>(*previous);
    hidden->instances[1].visible=false;t.eval.scene.world=hidden;
    rejects("hidden material",[&]{t.renderer.load(t.cast,t.eval.scene,t.jobs,AssetUpdate::Stage);});
    t.eval.scene.world=previous;
    t.render();ref.verify(t);
    for(auto variant:{"reverse","mono"}){
        t.configure(std::string("material-")+variant);
        t.render();ref.verify(t);
        ensure(!std::memcmp(t.data(0),image.data(),image.size()),"Physical order changed material result");
    }
    // Producers do not need a target of their own. Retain only the
    // consumer targets and verify there is no hidden copy or stale lane.
    t.configure("material-live");
    auto untargeted=*t.eval.graph.outputs;
    untargeted.targets.erase(untargeted.targets.begin()+2);
    std::erase_if(untargeted.bindings,[](auto& item){return item.target=="source";});
    t.replace(untargeted);
    auto viaEdge=t.render();
    ensure(viaEdge.routes.aliases==3&&!viaEdge.routes.copies&&viaEdge.phases==2&&
           !std::memcmp(t.data(0),image.data(),image.size()),"Unbound camera was dropped");

    // Rotate the actual box and permute its dimensions to keep the same
    // physical face. Its original screen axes now lie in XZ or ZY. Reorder
    // stage indices as well, so stale offsets and world-only UVs both fail.
    auto original=t.eval.scene.world;
    for(auto plane:{wire::MaterialPlane::XZ,wire::MaterialPlane::ZY}){
        auto moved=std::make_shared<World>(*original);
        auto& wall=moved->instances[1];
        if(plane==wire::MaterialPlane::XZ){
            std::swap(wall.dimensions.y,wall.dimensions.z);
            wall.rotation=glm::angleAxis(glm::radians(-90.f),glm::vec3(1,0,0));
        }else{
            std::swap(wall.dimensions.x,wall.dimensions.z);
            wall.rotation=glm::angleAxis(glm::radians(90.f),glm::vec3(0,1,0));
        }
        std::swap(moved->instances[0],moved->instances[1]);
        std::swap(moved->names[1],moved->names[2]);
        moved->names[1]="renamed";
        auto replacement=std::make_shared<wire::OutputPlan>(untargeted);
        for(auto& p:replacement->pipelines)if(p.materials){
            auto& binding=p.materials->front();
            binding.plane=plane;
            binding.object="renamed";
        }
        t.eval.graph.outputs=replacement;
        t.eval.scene.world=moved;
        t.renderer.prepareShaders(root/"spv",t.eval.graph);
        t.renderer.load(t.cast,t.eval.scene,t.jobs,AssetUpdate::Stage);
        t.renderer.finishShaders(true);
        t.render();
        unsigned checked=0,outliers=0;
        for(size_t i=0;i<2*pixels;++i){
            float before{},after{};
            std::memcpy(&before,ref.depth.data()+4*i,4);
            std::memcpy(&after,t.data(1)+4*i,4);
            if(std::abs(before-after)>3.e-7f||
               !std::memcmp(image.data()+8*i,ref.ordinary.data()+8*i,8))continue;
            auto a=ScreenReference::texel(image.data(),i),b=ScreenReference::texel(t.data(0),i);
            if(glm::length(a-b)>.01)++outliers;
            ++checked;
        }
        ensure(checked>1000&&outliers*1000<checked,"Rotated material lost its local coordinates");
        std::printf("stage_rotation plane=%u checked=%u outliers=%u\n",unsigned(plane),checked,outliers);
    }
    std::printf("stage_retired frames=%u\n",retired);
    std::printf("stage_material visible=%llu channels=%llu wrong=%llu outside=%llu max=%g mean=%g draws=%u/%u bytes=%llu\n",
                (unsigned long long)ref.visible,(unsigned long long)ref.count,(unsigned long long)ref.wrong,
                (unsigned long long)ref.outside,ref.worst,ref.total/ref.count,control.draws,live.draws,
                (unsigned long long)live.attachmentBytes);
    ensure(!ref.wrong&&!ref.outside&&ref.total/ref.count<.001,"Material projection or occlusion mismatch");
}
