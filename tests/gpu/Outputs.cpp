#include "gpu/graph/Outputs.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace {
using namespace studio::wire;
using namespace studio::gpu::outputs;
using Layers=std::vector<std::string>;

constexpr VkExtent2D eye{1600,900};
constexpr VkExtent2D desk{1920,1080};
constexpr uint32_t slots[]{0,1};
constexpr Endpoint endpoints[]{
    {"viewer",TargetKind::Window,desk,VK_FORMAT_B8G8R8A8_UNORM,TargetColor::Display,1,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT},
    {"headset",TargetKind::XR,eye,VK_FORMAT_R8G8B8A8_SRGB,TargetColor::Display,2,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,slots}
};
constexpr Capabilities caps{eye,{8192,8192},256,6,2,2,2,
                           VK_SAMPLE_COUNT_1_BIT|VK_SAMPLE_COUNT_4_BIT,4,endpoints};
constexpr auto display=ImageStage::Display;
constexpr auto present=ImageConversion::Present;
constexpr auto identity=ImageConversion::Identity;

void check(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}

template<class Change>
void rejects(OutputPlan plan,Change change,std::string_view message,Capabilities device=caps){
    change(plan);
    try{(void)compile(plan,device);}
    catch(const std::invalid_argument& error){
        if(std::string_view(error.what()).find(message)!=std::string_view::npos)return;
        throw;
    }
    throw std::runtime_error(std::string("Expected rejection: ")+std::string(message));
}
OutputBinding bind(std::string producer,std::string view,std::string name,
                   uint32_t layer=0,ImageConversion op=present,std::string output="monitor"){
    return {.pipeline=producer,.output=output,.view=view,.target=name,.targetLayer=layer,.conversion=op};
}
OutputPlan xr(){
    OutputPlan plan{.version=OutputPlanVersion};
    RenderPipeline head{.name="head",.views={{"left",ViewSource::XR,0},{"right",ViewSource::XR,1}},
                        .outputs={{"monitor",display}}};
    RenderPipeline orbit{.name="orbit",.views={{"camera",ViewSource::Camera,{},Camera{}}},
                         .width=768,.height=432,.samples=1,.outputs={{"monitor",display}}};
    plan.pipelines={head,orbit};
    plan.targets={{.name="headset",.kind=TargetKind::XR,.format=TargetFormat::Negotiated,
                   .color=TargetColor::Display,.layers=2},
                  {.name="viewer",.kind=TargetKind::Window,.format=TargetFormat::Negotiated,
                   .color=TargetColor::Display,.layers=1}};
    plan.bindings={bind("head","left","headset"),bind("head","right","headset",1),
                   bind("head","left","viewer")};
    return plan;
}
OutputPlan offline(uint32_t n){
    OutputPlan plan{.version=OutputPlanVersion};
    auto& src=plan.pipelines.emplace_back();
    src.name="array";
    src.outputs={{"rgba",ImageStage::Linear},{"depth",ImageStage::Depth},{"monitor",display}};
    plan.targets={{.name="film",.kind=TargetKind::Offscreen,.format=TargetFormat::Rgba16Float,
                   .color=TargetColor::Linear,.layers=n}};
    for(uint32_t i=0;i<n;++i){
        auto name="plane_"+std::to_string(i);
        src.views.push_back({name,ViewSource::Scene});
        plan.bindings.push_back(bind(src.name,name,"film",i,identity,"rgba"));
    }
    return plan;
}
void projection(){
    auto spec=xr();
    const auto p=compile(spec,caps);
    check(p.batches.size()==2&&p.batches[0].mask==3&&p.batches[1].mask==0,"Multiview plus mono");
    check(p.targets[0].drawMask==3,"native projection unnecessarily split");
    check(p.targets[0].routes[0].source.lane==0&&p.targets[0].routes[1].source.lane==1,"native XR projection");
    check(p.targets[1].routes[0].source.batch==0&&p.targets[1].routes[0].source.lane==0,"mirror");
    check(same(p.pipelines[1].extent,{768,432})&&p.pipelines[1].samples==1&&p.pipelines[0].samples==4,
          "individual samples and extents");
    spec.bindings[2]=bind("orbit","camera","viewer");
    const auto alternative=compile(spec,caps);
    check(alternative.targets[1].routes[0].source.batch==1,"camera binding");
    check(alternative.targets[0].routes[1].source.lane==1,"preview switched XR routing");
    spec.pipelines[0].grouping=ViewGrouping::Strict;
    spec.pipelines[0].groups=std::vector<ViewGroup>{{{"right","left"}}};
    const auto flipped=compile(spec,caps,&p);
    check(flipped.targets[0].routes[0].source.lane==1&&flipped.targets[0].routes[1].source.lane==0,
          "strict physical order");
    check(flipped.pipelines[0].views[0].previous.lane==0&&flipped.pipelines[0].views[1].previous.lane==1,
          "physical reorder lost history");
    std::swap(spec.pipelines[0].views[0],spec.pipelines[0].views[1]);
    std::swap(spec.pipelines[0],spec.pipelines[1]);
    const auto moved=compile(spec,caps,&flipped);
    check(moved.pipelines[1].views[0].previous.batch==0&&moved.pipelines[1].views[0].previous.lane==0&&
          moved.pipelines[1].views[1].previous.lane==1,"logical reorder lost history");
    spec.pipelines[1].samples=1;
    const auto changed=compile(spec,caps,&moved);
    check(changed.pipelines[1].views.front().previous.batch==none,"retained incompatible history");

    spec=xr();
    auto other=spec.pipelines[0];
    other.name="other";
    other.views.erase(other.views.begin());
    spec.pipelines[0].views.pop_back();
    spec.pipelines[0].after=Layers{"other"};
    spec.pipelines.push_back(other);
    spec.bindings[1].pipeline=other.name;
    auto split=compile(spec,caps,&p);
    check(split.batches.size()==3&&
          std::ranges::all_of(split.batches,[](const Batch& b){return !b.mask;}),"split topology");
    check(split.phases.size()==2&&split.phases.back()==std::vector<uint32_t>{0},"missing GPU dependency phase");
    check(!split.targets[0].drawMask,"merged independent source projections");
    check(split.targets[0].routes[1].source.batch==2&&split.targets[0].routes[1].source.lane==0,
          "second pipeline supplies XR right");
    check(split.pipelines[2].views[0].previous.batch==none,"reused identity from another pipeline");
    rejects(spec,[](auto& s){s.pipelines[2].after=Layers{"head"};},"cycle");
    rejects(spec,[](auto& s){s.pipelines[2].after=Layers{"lost"};},"unknown upstream");
}
void layers(){
    auto spec=offline(2);
    auto p=compile(spec,caps);
    auto encoder=spec;
    encoder.targets.front().kind=TargetKind::Encoder;
    rejects(encoder,[](auto&){},"encoder target");
    auto local=caps;
    local.linearEncoder=true;
    auto bound=compile(encoder,local);
    check(bound.streams.size()==1&&bound.streams.front().target==0&&bound.targets.front().adapter==none&&bound.targets.front().transfer==Transfer::Alias,
          "Local encoder must read the unmodified stereo result");
    auto paired=encoder;
    for(auto& b:paired.bindings)b.depth="depth";
    auto coupled=compile(paired,local);
    const auto& z=coupled.targets[0].depth;
    check(z&&!z->depth&&z->color==TargetColor::Depth&&z->format==VK_FORMAT_D32_SFLOAT&&
          z->transfer==Transfer::Alias&&z->aliasBatch==coupled.targets.front().aliasBatch&&
          z->routes.size()==2&&z->routes[1].stage==ImageStage::Depth&&coupled.streams.size()==1,
          "Paired stereo attachment has a different source or a second clock");
    auto flipped=paired;
    std::swap(flipped.bindings[0].targetLayer,flipped.bindings[1].targetLayer);
    auto swap=compile(flipped,local);
    check(swap.targets[0].depth->transfer==Transfer::Copy&&swap.targets[0].depth->routes[0].layer==1&&
          swap.targets[0].depth->routes[0].source.lane==0,"Z lost the writer's layer permutation");
    rejects(paired,[](auto& s){s.bindings[1].depth.reset();},"cover all",local);
    rejects(paired,[](auto& s){s.bindings[0].depth="missing";},"unresolved depth",local);
    rejects(paired,[](auto& s){s.bindings[0].depth="rgba";},"not a depth image",local);
    rejects(paired,[](auto& s){s.targets[0].kind=TargetKind::Offscreen;},"only a local",local);
    rejects(encoder,[](auto& s){s.targets.front().layers=3;},"linear RGBA16F",local);
    rejects(encoder,[](auto& s){s.targets.front().format=TargetFormat::Rgba8Unorm;},"linear RGBA16F",local);
    rejects(encoder,[](auto& s){
        auto other=s.targets.front();other.name="duplicate";s.targets.push_back(other);
    },"missing destination layer",local);
    Endpoint endpoint{"film",TargetKind::Encoder,eye,VK_FORMAT_R16G16B16A16_SFLOAT,TargetColor::Linear,
                      2,VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    auto configured=local;
    configured.endpoints=std::span(&endpoint,1);
    rejects(paired,[](auto&) {},"only a local",configured);
    auto linked=compile(encoder,configured);
    check(linked.streams.empty()&&linked.targets.front().adapter==0&&linked.targets.front().transfer==Transfer::Copy,
          "Encoder must write its own acquired image");
    endpoint.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
    rejects(encoder,[](auto&){},"adapter usage",configured);
    check(p.targets[0].transfer==Transfer::Alias&&p.targets[0].aliasBatch==0,"unnecessary GPU copy");
    spec.pipelines[0].grouping=ViewGrouping::Disabled;
    p=compile(spec,caps);
    check(p.batches.size()==2&&p.targets[0].transfer==Transfer::Copy,"disabled Multiview");
    spec=offline(7);
    p=compile(spec,caps);
    check(p.batches.size()==4&&p.batches.back().mask==0&&p.targets[0].routes[6].source.batch==3,
          "odd view count split");
    auto wide=caps;wide.shaderWidth=8;
    p=compile(spec,wide);
    check(p.batches.size()==2&&p.batches.front().mask==63,"device-limited grouping");
    wide.maxLayers=4;
    rejects(spec,[](auto&){},"target layer",wide);
    wide=caps;wide.multiviewWidth=32;wide.shaderWidth=32;
    p=compile(offline(33),wide);
    check(p.batches.size()==2&&p.batches.front().mask==UINT32_MAX&&p.batches.back().mask==0,"32-bit mask");
    spec=offline(2);
    auto& t=spec.targets[0];
    t.layers=1;
    t.width=2048;t.height=1024;
    auto& a=spec.bindings[0];auto& b=spec.bindings[1];
    b.targetLayer=0;
    a.conversion=b.conversion=ImageConversion::Scale;
    a.targetRegion=PixelRegion{0,0,1024,1024};
    b.targetRegion=PixelRegion{1024,0,1024,1024};
    p=compile(spec,caps);
    check(p.targets[0].transfer==Transfer::Blit&&!p.targets[0].clear,"two adjacent nonoverlapping regions");
    a.targetRegion->width=1000;
    check(compile(spec,caps).targets[0].clear,"partially uninitialized target");
    rejects(spec,[](auto& s){s.bindings[0].targetRegion->width=1025;},"conflicting");
    rejects(spec,[](auto& s){s.bindings[0].sourceRegion=PixelRegion{UINT32_MAX,0,1,1};},"region");
    rejects(spec,[](auto& s){s.bindings[1].targetRegion->height=0;},"region");
}
Plan::Phases requested(const Plan& plan,bool displaySample,std::initializer_list<uint32_t> streams={}){
    auto mask=displaySample?plan.foreground:Demand{};
    for(auto i:streams)mask|=plan.streams.at(i).demand;
    Plan::Phases work;
    auto result=plan.active(mask,work);
    return {result.begin(),result.end()};
}
void cameraDemand(){
    auto local=caps;
    local.linearEncoder=true;
    auto spec=offline(2);
    spec.pipelines.push_back({.name="camera",.views={{"lens",ViewSource::Scene,0}},
                              .outputs={{"rgb",ImageStage::Linear}}});
    spec.targets.push_back({.name="capture",.kind=TargetKind::Encoder,.format=TargetFormat::Rgba16Float,
                            .color=TargetColor::Linear,.layers=1});
    spec.bindings.push_back(bind("camera","lens","capture",0,identity,"rgb"));
    const auto base=compile(spec,local);
    check(requested(base,true)==Plan::Phases{{0}}&&requested(base,true,{0})==Plan::Phases{{0,1}}&&
          requested(base,false,{0})==Plan::Phases{{1}},"Camera without consumers still runs");
    auto fixed=spec;
    fixed.pipelines.back().schedule=RenderSchedule{.clock=RenderClock::Fixed,.frequencyHz=15};
    auto periodic=compile(fixed,local);
    check(periodic.runnable()&&periodic.streams.front().frequencyHz==15,"Fixed current camera was not admitted");
    fixed.pipelines.front().after=Layers{"camera"};
    check(!compile(fixed,local).runnable(),"A fixed camera cannot feed a display every frame");
    auto deferred=spec;
    deferred.pipelines.back().samples=1;
    deferred.pipelines.back().schedule=RenderSchedule{.clock=RenderClock::Progressive,.snapshot=SnapshotPolicy::Frozen,
                                                     .event="capture",.budgetUs=100};
    auto plan=compile(deferred,local);
    check(plan.runnable()&&plan.streams[0].frozen==1&&plan.foreground==base.foreground,
          "Independent frozen camera not admitted");
    auto depth=deferred;
    depth.pipelines.back().outputs.push_back({"z",ImageStage::Depth});
    depth.bindings.back().depth="z";
    auto frozen=compile(depth,local);
    check(frozen.runnable()&&frozen.streams[0].frozen==1&&frozen.targets.back().depth&&
          frozen.foreground==base.foreground,"A depth partner scheduled a second frozen producer");
    auto invalid=deferred;
    invalid.pipelines.back().schedule->event="unhandled";
    check(compile(invalid,local).streams[0].frozen==1,"Device interpreted an application event name");
    auto multi=depth;
    multi.pipelines.back().samples=4;
    multi.pipelines.back().views.push_back({"second",ViewSource::Scene,1});
    multi.targets.back().layers=2;
    auto extra=bind("camera","second","capture",1,identity,"rgb");
    extra.depth="z";multi.bindings.push_back(extra);
    auto combined=compile(multi,local);
    check(combined.runnable()&&combined.streams[0].frozen==1&&
          combined.targets.back().transfer==Transfer::Alias&&
          combined.pipelines.back().samples==VK_SAMPLE_COUNT_4_BIT&&
          combined.batches.back().mask==3,"Resolved multiview camera was not retained");
    multi.pipelines.back().grouping=ViewGrouping::Disabled;
    auto separate=compile(multi,local);
    check(separate.runnable()&&separate.streams[0].frozen==1&&
          separate.targets.back().transfer==Transfer::Copy&&
          separate.pipelines.back().batches.size()==2,"Frozen file lost split views");
    rejects(multi,[](auto& x){x.pipelines.back().samples=2;},"unsupported coverage",local);
    auto mixedShutters=multi;
    mixedShutters.pipelines.push_back(multi.pipelines.back());
    mixedShutters.pipelines.back().name="foreign";
    mixedShutters.bindings.back().pipeline="foreign";
    auto unrelated=compile(mixedShutters,local);
    check(!unrelated.runnable()&&!unrelated.canFreeze(unrelated.targets.back()),
          "Merged two independent shutter producers");
    invalid=deferred;invalid.pipelines.front().after=Layers{"camera"};
    check(!compile(invalid,local).runnable(),"Deferred results cannot produce the current display");
    invalid=deferred;invalid.pipelines.back().after=Layers{invalid.pipelines.front().name};
    check(!compile(invalid,local).runnable(),"Frozen camera ignored a predecessor");
    deferred.pipelines.back().schedule=RenderSchedule{.clock=RenderClock::Event,.snapshot=SnapshotPolicy::Frozen,
                                                     .event="capture"};
    check(compile(deferred,local).runnable(),"Independent event camera not admitted");
    auto chain=spec;
    chain.pipelines.push_back({.name="conversion",.views={{"source",ViewSource::Scene,0}},
                               .outputs={{"rgb",ImageStage::Linear}}});
    chain.pipelines[1].after=Layers{"conversion"};
    const auto indirect=compile(chain,local);
    check(requested(indirect,true)==Plan::Phases{{0}}&&
          requested(indirect,false,{0})==Plan::Phases{{2},{1}},"Camera-only predecessor ran outside its demand set");
    auto multiple=chain;
    multiple.pipelines[1].schedule=RenderSchedule{.clock=RenderClock::Fixed,.frequencyHz=15};
    auto second=multiple.pipelines[1];
    second.name="fast";
    second.schedule->frequencyHz=24;
    multiple.pipelines.push_back(second);
    auto output=multiple.targets.back();
    output.name="record";
    multiple.targets.push_back(output);
    multiple.bindings.push_back(bind("fast","lens","record",0,identity,"rgb"));
    output.name="mirror";
    multiple.targets.push_back(output);
    multiple.bindings.push_back(bind("camera","lens","mirror",0,identity,"rgb"));
    auto split=compile(multiple,local);
    check(split.runnable()&&split.streams.size()==3&&split.streams[0].frequencyHz==15&&
          split.streams[1].frequencyHz==24&&split.streams[2].frequencyHz==15,
          "Independent current clocks and fan-out");
    check(requested(split,true)==Plan::Phases{{0}}&&
          requested(split,false,{1})==Plan::Phases{{2},{3}}&&
          requested(split,false,{0,2})==Plan::Phases{{2},{1}}&&
          requested(split,true,{0,1,2})==Plan::Phases{{0,2},{1,3}}&&
          requested(split,false).empty(),"A stream pulled an inactive sibling or duplicated its producer");
    auto mixed=multiple;
    mixed.pipelines.back().after=Layers{"camera"};
    check(!compile(mixed,local).runnable(),"Fixed predecessor reused across different deadlines");
    mixed=multiple;
    mixed.targets.back().layers=2;
    rejects(mixed,[](auto& s){s.bindings.push_back(bind("fast","lens","mirror",1,identity,"rgb"));},
            "one target requires a common clock",local);
    auto wide=spec;
    for(uint32_t i=2;i<64;++i){
        auto other=wide.pipelines[1];
        other.name="pipeline-"+std::to_string(i);
        wide.pipelines.push_back(other);
    }
    wide.bindings.back().pipeline=wide.pipelines.back().name;
    auto highest=compile(wide,local);
    check(highest.streams.back().demand==bit(63)&&requested(highest,false,{0})==Plan::Phases{{63}},
          "The final pipeline bit was lost");
    rejects(wide,[](auto& s){s.pipelines.push_back(s.pipelines.back());},"64 pipelines",local);
    auto crowd=spec;
    while(crowd.targets.size()<256){
        auto duplicate=crowd.targets.back();
        duplicate.name="endpoint-"+std::to_string(crowd.targets.size());
        crowd.targets.push_back(duplicate);
        crowd.bindings.push_back(bind("camera","lens",duplicate.name,0,identity,"rgb"));
    }
    const auto many=compile(crowd,local);
    check(many.streams.size()==255&&many.streams.back().target==255&&
          requested(many,false,{0,254})==Plan::Phases{{1}},"Endpoint index used as a producer bit");
    rejects(crowd,[](auto& s){s.targets.push_back(s.targets.back());},"256 targets",local);
    auto shared=spec;
    shared.targets.push_back({.name="other",.kind=TargetKind::Offscreen,.format=TargetFormat::Rgba16Float,
                              .color=TargetColor::Linear,.layers=1});
    shared.bindings.push_back(bind("camera","lens","other",0,identity,"rgb"));
    check(requested(compile(shared,local),true)==base.phases,"Secondary sink lost its source");
    auto history=spec;
    history.pipelines[1].outputs.push_back({"history",display});
    check(requested(compile(history,local),true)==base.phases,"Skipped a retained display history");
    auto dependency=spec;
    dependency.pipelines.front().after=Layers{"camera"};
    check(requested(compile(dependency,local),true)==Plan::Phases{{1},{0}},
          "Camera is required by a foreground predecessor edge");
    spec.pipelines.back().after=Layers{"array"};
    check(requested(compile(spec,local),false,{0})==Plan::Phases{{0},{1}},
          "Offscreen sample dropped an upstream dependency");
}

void materials(){
    auto s=offline(2);
    auto producer=s.pipelines.front();
    producer.name="lens";
    s.pipelines.push_back(producer);
    using Bindings=std::vector<PipelineMaterial>;
    auto& main=s.pipelines.front();
    main.materials=Bindings{{"back",MaterialSlot::Emission,{"lens","rgba","plane_0"}},
                            {"front",MaterialSlot::Emission,{"lens","rgba","plane_1"},MaterialPlane::XZ}};
    auto a=compile(s,caps);
    check(a.phases==Plan::Phases{{1},{0}}&&a.pipelines[0].after==std::vector<uint32_t>{1}&&
          a.pipelines[0].sampledBatches==std::vector<uint32_t>{1}&&a.materialImages==std::vector<uint32_t>{1},
          "missing material edge or repeated source array");
    main.after=Layers{"lens"};
    auto& lens=s.pipelines.back();
    lens.grouping=ViewGrouping::Strict;
    lens.groups=std::vector<ViewGroup>{{{"plane_1","plane_0"}}};
    auto b=compile(s,caps,&a);
    check(b.pipelines[0].materials.at(0).source.lane==1&&b.pipelines[0].materials.at(1).source.lane==0&&
          b.pipelines[0].views[0].previous.batch==0,"physical reorder changed logical material identity");
    lens.grouping=ViewGrouping::Disabled;lens.groups.reset();
    std::ranges::reverse(*main.materials);
    auto c=compile(s,caps,&b);
    check(c.pipelines[0].sampledBatches==std::vector<uint32_t>{1,2}&&c.phases==Plan::Phases{{1,2},{0}}&&
          c.pipelines[0].views[1].previous.batch==0,"split source groups lost a material or its history");
    main.materials->front().source.view="plane_0";
    auto d=compile(s,caps,&c);
    check(d.pipelines[0].views[1].previous.batch==none&&d.pipelines[1].views[0].previous.batch==1,
          "material edit retained the wrong history");
    rejects(s,[](auto& p){auto& x=*p.pipelines[0].materials;x.push_back(x.front());},"duplicate");
    rejects(s,[](auto& p){p.pipelines[0].materials->front().source.pipeline="array";},"own output");
    rejects(s,[](auto& p){p.pipelines[0].materials->front().source.output="monitor";},"linear color");
    rejects(s,[](auto& p){p.pipelines[0].materials->front().source.output="depth";},"linear color");
    rejects(s,[](auto& p){p.pipelines[0].materials->front().source.output="bad";},"material output");
    rejects(s,[](auto& p){p.pipelines[0].materials->front().source.view="bad";},"material view");
    rejects(s,[](auto& p){p.pipelines[0].materials->front().source.pipeline="bad";},"material pipeline");
    rejects(s,[](auto& p){p.pipelines[0].materials->front().slot=MaterialSlot(37);},"material slot");
    rejects(s,[](auto& p){p.pipelines[0].materials->front().plane=MaterialPlane(37);},"material plane");
    rejects(s,[](auto& p){
        p.pipelines[0].after.reset();
        p.pipelines[1].materials=Bindings{{"mirror",MaterialSlot::Emission,{"array","rgba","plane_0"}}};
    },"cycle");
    rejects(s,[](auto& p){p.pipelines[1].after=Layers{"array"};},"cycle");
    main.materials.reset();
    check(compile(s,caps,&d).pipelines[0].views[0].previous.batch==none,"removed material retained history");
}
void admission(){
    auto spec=xr();
    rejects(spec,[](auto& s){++s.version;},"version");
    rejects(spec,[](auto& s){s.pipelines[0].grouping=ViewGrouping(91);},"unknown view grouping");
    rejects(spec,[](auto& s){s.bindings.clear();},"bindings");
    rejects(spec,[](auto& s){s.targets.clear();},"targets");
    rejects(spec,[](auto& s){s.bindings[0].view="right";},"XR projection");
    rejects(spec,[](auto& s){s.bindings[0].targetLayer=2;},"out of bounds");
    rejects(spec,[](auto& s){s.bindings[0].sourceLayer=1;},"source layer");
    rejects(spec,[](auto& s){s.pipelines[0].views[0].sourceIndex=2;},"projection index");
    rejects(spec,[](auto& s){s.pipelines[0].views[1].name="left";},"duplicate");
    rejects(spec,[](auto& s){s.pipelines[1].views.front().camera.reset();},"camera definition");
    rejects(spec,[](auto& s){s.pipelines[1].height.reset();},"both dimensions");
    rejects(spec,[](auto& s){s.pipelines[1].width=9000;},"extent");
    rejects(spec,[](auto& s){s.pipelines[1].samples=3;},"coverage");
    rejects(spec,[](auto& s){s.pipelines[1].samples=8;},"coverage");
    rejects(spec,[](auto& s){s.bindings[1].output="missing";},"unresolved output");
    rejects(spec,[](auto& s){s.bindings.erase(s.bindings.begin()+1);},"missing destination");
    rejects(spec,[](auto& s){s.targets[1].format=TargetFormat::Rgba16Float;},"adapter");
    rejects(spec,[](auto& s){s.targets[1].samples=4;},"single-sample");
    auto weak=caps;weak.endpoints={};
    rejects(spec,[](auto&){},"no adapter",weak);
    weak=caps;weak.xrViews=0;
    rejects(spec,[](auto&){},"projection index",weak);
    auto shape=spec;
    shape.pipelines[0].grouping=ViewGrouping::Strict;
    shape.pipelines[0].groups=std::vector<ViewGroup>{{{"left","right"}}};
    weak=caps;weak.shaderWidth=1;
    rejects(shape,[](auto&){},"width",weak);
    rejects(shape,[](auto& s){s.pipelines[0].groups->at(0).views.pop_back();},"missing from");
    rejects(shape,[](auto& s){s.pipelines[0].groups->at(0).views[1]="left";},"more than once");
    rejects(shape,[](auto& s){s.pipelines[0].views[0].source=ViewSource::Scene;},"incompatible projection");
    spec=offline(2);
    rejects(spec,[](auto& s){
        auto second=s.pipelines.front();
        second.name="latest";
        second.schedule=RenderSchedule{.clock=RenderClock::Display,.snapshot=SnapshotPolicy::Latest};
        s.bindings[1].pipeline=second.name;
        s.pipelines.push_back(second);
    },"common clock and snapshot");
    rejects(spec,[](auto& s){s.targets[0].format=TargetFormat::Rgba8Srgb;},"format conversion");
    rejects(spec,[](auto& s){s.targets[0].color=TargetColor::Depth;},"color or depth");
    rejects(spec,[](auto& s){s.bindings[1].sourceRegion=PixelRegion{100,200,1,1};},"rescale");
    rejects(spec,[](auto& s){s.pipelines[0].schedule=RenderSchedule{RenderClock::Fixed};},"frequency");
    spec.pipelines[0].schedule=RenderSchedule{.clock=RenderClock::Fixed,.frequencyHz=50};
    check(compile(spec,caps).pipelines[0].schedule.intervalSeconds==.02,"fixed clock");
    spec.pipelines[0].schedule=RenderSchedule{.clock=RenderClock::Progressive,.snapshot=SnapshotPolicy::Frozen,
                                            .event="snap",.budgetUs=500};
    check(compile(spec,caps).pipelines[0].schedule.budgetUs==500,"progressive budget");
    rejects(spec,[](auto& s){s.pipelines[0].schedule->snapshot=SnapshotPolicy::Current;},"frozen snapshot");
}
}
int main()try{
    projection();layers();cameraDemand();materials();admission();
    std::puts("validated logical views, physical batches, XR mapping, history, writes and rejection cases");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"outputs: %s\n",e.what());return 1;
}
