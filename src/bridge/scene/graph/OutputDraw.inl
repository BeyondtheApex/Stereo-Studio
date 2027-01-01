// Explicit routes can address a source lane with the same numeric value
// as a desktop preview mode. Preserve that distinction up to the shader.
static void drawPresentation(Frame& frame,const KernelRef& program,const bridge::SceneParameters& args,
                             const Image& target,uint32_t mode,bool selectLane){
    Params pc{};
    pc.flags.y=mode;
    pc.flags.z=uint32_t(target.format==VK_FORMAT_R8G8B8A8_SRGB||target.format==VK_FORMAT_B8G8R8A8_SRGB);
    pc.flags.w=uint32_t(selectLane);
    bridge::bindScene(frame.commands,program,args,pc);
    render::Draw{3}.record(frame.cmd);++frame.draws;
}
void SceneRenderer::Impl::present(Frame& f,uint32_t slot,uint32_t index,Viewport area){
    auto cmd=f.cmd;
    auto& out=*f.outputs[index].image;
    const bool projected=index==active->projectionAdapter;
    if(projected||index!=primary)area={0,0,int(out.extent.width),int(out.extent.height),projected?4:area.mode};
    beginPass(cmd,&out,nullptr,projected?active->plan.batches.front().mask:0);
    if(area.width>0&&area.height>0){
        Rendering::viewport(cmd,{{area.x,area.y},{uint32_t(area.width),uint32_t(area.height)}});
        drawPresentation(f,active->native[index],active->batches.front().slots[slot].args,
                         out,uint32_t(area.mode),false);
    }
    Rendering::end(cmd);
}
void SceneRenderer::Impl::route(Frame& f,uint32_t slot,uint32_t index,Image& image){
    auto& target=active->plan.targets[index];
    auto cmd=f.cmd;
    auto draw=[&](const outputs::Route& r){
        Rendering::viewport(cmd,r.viewport,r.write);
        auto& v=active->batches[r.source.batch].slots[slot];
        drawPresentation(f,active->sinks[index].present,v.args,image,
                         target.drawMask?4u:r.source.lane,!target.drawMask);
    };
    uint32_t passes=target.drawMask?1u:target.layers;
    for(uint32_t layer=0;layer<passes;++layer){
        beginPass(cmd,&image,nullptr,target.drawMask,nullptr,target.drawMask?image.view:image.slice(layer));
        if(target.drawMask)draw(target.routes.front());
        else for(auto& r:target.routes)if(r.layer==layer)draw(r);
        Rendering::end(cmd);
    }
}
