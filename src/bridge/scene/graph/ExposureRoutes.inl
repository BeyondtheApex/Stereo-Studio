// The implicit stereo project and explicitly routed files use the same GPU
// accumulator. Complete each bound route before sampling the destination,
// including copies, crops, layer reorders and scaling.
const auto& actions=request.exposure;
const auto count=std::ranges::count_if(actions,[](const auto& op){return bool(op.complete);});
if(f.exposures.size()<size_t(count))f.exposures.resize(size_t(count));
auto available=std::span(f.exposures);
auto integrate=[&](uint32_t stream,std::span<const ExposureOp> ops,Id color,Image& image,const RoutedDepth& depth){
    auto& pass=consumers.at(stream).exposure;
    ensure(bool(pass),"An exposure needs a prepared accumulator");
    f.readbackBytes+=pass->schedule(ops,g,f.commands,color,image,depth.id,depth.image,depth.projection,available);
    const auto done=std::ranges::count_if(ops,[](const auto& op){return bool(op.complete);});
    available=available.subspan(size_t(done));
};
if(plan.streams.empty()){
    ensure(std::ranges::all_of(actions,[](const auto& op){return !op.stream;}),"Unknown implicit exposure");
    integrate(0,actions,photo,radiance,request.depth?RoutedDepth{z,&primary.depth,{{},f.nearPlane,f.farPlane}}:RoutedDepth{});
}else{
    auto remaining=std::span(actions);
    while(!remaining.empty()){
        const auto index=remaining.front().stream;
        const auto& stream=plan.streams.at(index);
        ensure(stream.frozen==outputs::none&&!integrated.test(index),"Duplicate or frozen exposure group");
        integrated.set(index);
        const auto& target=plan.targets[stream.target];
        auto& sink=surfaces.sinks[stream.target];
        const bool alias=target.transfer==outputs::Transfer::Alias;
        auto& image=alias?surfaces.batches.at(target.aliasBatch).slots[slot].hdr:sink.storage;
        auto destination=alias?Id{}:gpu::bind(g,target.name.c_str(),image,Owner::History);
        sink.result=sink.routes.schedule(g,target,surfaces.resources,destination,f.routes,{});
        auto stop=std::ranges::find_if(remaining,[&](const auto& op){return op.stream!=index;});
        const auto length=size_t(stop-remaining.begin());
        const auto ops=remaining.first(length);
        const bool anchor=target.depth&&std::ranges::any_of(ops,[](const auto& op){return op.anchor;});
        integrate(index,ops,sink.result,image,readTarget(stream.target,anchor));
        remaining=remaining.subspan(length);
    }
}
