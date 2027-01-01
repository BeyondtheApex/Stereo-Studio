// Configuration changes negotiate the new route before swapping storage.
// Active slots retain their old command data, readbacks and timeline points.
bool SceneRenderer::Impl::refreshOutput(uint32_t index){
    auto& a=adapters[index];
    auto change=a.ops->probe(a.owner,a.optional);
    if(change.state==OutputChange::Current)return true;
    if(change.state==OutputChange::Unavailable)return false;
    ensure(!pending,"Finish shader preparation before resizing outputs");
    if(a.rejectedGeneration==active->generation&&outputs::same(a.rejected.extent,change.extent)&&
       a.rejected.usage==change.usage)return false;
    auto next=a.endpoint();
    next.extent=change.extent;
    next.usage=change.usage;
    std::optional<outputs::Plan> candidate;
    if(active->explicitPlan()&&(!outputs::same(a.e.extent,next.extent)||a.e.usage!=next.usage)){
        auto endpoints=active->endpoints;
        endpoints[index]=next;
        auto limits=active->limits;
        limits.endpoints=endpoints;
        try{
            candidate=outputs::compile(*active->graph.outputs,limits);
            outputs::validate(vk.gpu,*candidate);
            if(!fitsSinks(*active,*candidate))
                throw std::invalid_argument("Replacement output needs a different attachment");
        }catch(const std::invalid_argument& error){
            if(a.optional){
                a.rejectedGeneration=active->generation;
                a.rejected=change;
                return false;
            }
            throw WindowConfigurationError(error.what());
        }
    }
    // Optional adapters prove their own retirement in probe(), without
    // waiting for unrelated frames or stealing the display clock.
    if(!a.optional)drain();
    if(!a.ops->replace(a.owner))return false;
    a.rejectedGeneration=0;
    a.e.extent=next.extent;
    a.e.usage=next.usage;
    active->endpoints[index]=a.endpoint();
    if(candidate)publishRoutes(*active,*candidate);
    return true;
}

VkResult SceneRenderer::Impl::abandonOutputs()noexcept{
    acquiredSlot=outputs::none;filesOnly=false;
    VkResult result=VK_SUCCESS;
    for(auto& a:adapters)if(a.held){
        auto status=a.ops->abandon?a.ops->abandon(a.owner):VK_SUCCESS;
        if(status==VK_SUCCESS)a.held=false;
        else if(result==VK_SUCCESS)result=status;
    }
    return result;
}

bool SceneRenderer::Impl::beginOutputs(uint32_t slot){
    if(!managed)return true;
    ensure(bool(active),"Configure output routes before acquiring images");
    auto& f=frame[slot];
    // Negotiate the entire active group before acquiring the first binary
    // signal. A rejected resize leaves other endpoints untouched.
    for(uint32_t i=0;i<adapters.size();++i){
        auto& a=adapters[i];
        f.outputs[i]={};
        a.eligible=a.managed()&&!a.disabled&&active->routed[i];
        if(a.eligible&&a.ops->probe&&!refreshOutput(i)){
            if(!a.optional)return false;
            a.eligible=false;
        }
    }
    try{
        for(uint32_t i=0;i<adapters.size();++i){
            auto& a=adapters[i];
            if(!a.eligible)continue;
            if(a.ops->acquire(a.owner,slot,a.optional,f.outputs[i])){
                a.held=true;
                ensure(f.outputs[i].image,"Output returned a missing image");
            }else{
                f.outputs[i]={};
                if(a.optional)continue;
                STUDIO_VK(abandonOutputs());
                return false;
            }
        }
    }catch(...){
        checkResult(abandonOutputs(),"Rollback output acquisition");
        throw;
    }
    acquiredSlot=slot;
    return true;
}

void SceneRenderer::Impl::presentOutputs(const Frame& f,bool propagate){
    // An individual presentation failure cannot orphan an already submitted
    // signal from a different endpoint. Attempt every handoff exactly once.
    std::exception_ptr first;
    for(size_t i=0;i<adapters.size();++i){
        const auto& a=adapters[i];
        if(!f.outputs[i].image||!a.ops||!a.ops->present)continue;
        try{a.ops->present(a.owner);}
        catch(...){if(!first)first=std::current_exception();}
    }
    if(first&&propagate)std::rethrow_exception(first);
}

void SceneRenderer::setOutputs(std::span<const OutputAdapter> entries){
    ensure(!impl->pending&&!impl->active,"Configure adapters before preparing shaders");
    std::vector<Adapter> adapters;
    adapters.reserve(entries.size());
    uint32_t primary=outputs::none,manual=0;
    for(const auto& entry:entries){
        const auto& e=entry.target;
        ensure(e.extent.width&&e.extent.height&&e.layers&&e.format!=VK_FORMAT_UNDEFINED&&e.usage,
               "Incomplete output capabilities");
        ensure(!entry.synchronizedReuse||(entry.ops&&entry.ops->acquire&&entry.ops->current),
               "Synchronized reuse requires a live acquisition protocol");
        if(entry.ops){
            ensure(entry.owner,"Missing output owner");
            ensure(bool(entry.ops->probe)==bool(entry.ops->replace),"Incomplete output negotiation");
            for(const auto& other:adapters)
                ensure(other.owner!=entry.owner||other.ops!=entry.ops,"Duplicate output owner");
        }
        if(e.kind==wire::TargetKind::Window){
            if(primary==outputs::none)primary=uint32_t(adapters.size());
            for(const auto& other:adapters)if(other.e.kind==e.kind)
                ensure(!other.name.empty()&&!e.name.empty()&&other.name!=e.name,
                       "Multiple windows require distinct output names");
        }
        if(e.kind==wire::TargetKind::XR)ensure(!entry.optional,"Projected views require a current sample");
        auto& a=adapters.emplace_back(entry);
        if(!a.managed())++manual;
    }
    for(auto& f:impl->frame){
        f.outputs.resize(entries.size());
        f.acquiredImages.resize(entries.size());
        f.waits.reserve(entries.size());
        f.signals.reserve(entries.size());
    }
    impl->managed=manual<entries.size();
    impl->manual=manual;
    impl->primary=primary;
    impl->adapters=std::move(adapters);
}

bool SceneRenderer::detachOutput(uint32_t index){
    auto& self=*impl;
    auto& a=self.adapters.at(index);
    ensure(!self.preparedTicket&&self.acquiredSlot==outputs::none&&!a.held,
           "Detach outputs between frames");
    // Required means wait while attached, not that a device must exist forever.
    // Manual image arrays keep a fixed shape and are supplied by their owner.
    ensure(a.managed(),"Only managed outputs can detach");
    a.disabled=true;
    if(a.last){
        const auto status=self.vk.wait(a.last,0);
        if(status==VK_TIMEOUT)return false;
        checkResult(status,"Check detached output readers");
        a.last={};
    }
    if(a.ops&&a.ops->finish){
        const auto status=a.ops->finish(a.owner,false);
        if(status==VK_TIMEOUT||status==VK_NOT_READY)return false;
        checkResult(status,"Retire detached output");
    }
    for(auto& f:self.frame){
        f.outputs[index]={};
        f.acquiredImages[index]={};
    }
    if(self.active)for(auto& sink:self.active->sinks)if(sink.adapter==index)sink.acquired=nullptr;
    a.ops=nullptr;
    a.owner=nullptr;
    return true;
}
