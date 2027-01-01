#include "gpu/Device.hpp"
#include "gpu/graph/Commands.hpp"
#include "renderer/TextureStream.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>

namespace {
using namespace studio;
using namespace studio::render;
using namespace studio::gpu;

void reject(auto fn){
    try{fn();}catch(const std::exception&){return;}
    throw std::runtime_error("Unexpected texture admission");
}
void wait(Device& d,TimelinePoint p){STUDIO_VK(d.wait(p,10'000'000'000ull));}
void check(std::span<const std::byte> bytes,unsigned index,float expected){
    float actual{};
    ensure(bytes.size()>=4*(index+1),"Truncated samples");
    std::memcpy(&actual,bytes.data()+index*4,4);
    if(!(std::abs(actual-expected)<.001f)){
        std::fprintf(stderr,"Sample %u: expected %.5f, actual %.5f\n",index,expected,actual);
        throw std::runtime_error("Wrong sampled value");
    }
}
void ranges(Device& d){
    Resources pool(d,1),consumer(d,1);
    Commands commands(d,d.graphQueue(),1);
    auto flags=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    constexpr auto f=VK_FORMAT_R32_SFLOAT;
    constexpr auto one=VK_SAMPLE_COUNT_1_BIT;
    auto allocate=[&](VkExtent2D size,uint32_t layers,uint32_t mips,ImageShape shape){
        return pool.image(size,f,flags,layers,mips,one,Owner::Slot,"field",shape);
    };
    reject([&]{allocate({4,4},2,1,{2,false});});
    reject([&]{allocate({4,4},1,1,{1,true});});
    reject([&]{allocate({4,4},7,1,{0,true});});
    reject([&]{allocate({4,2},6,1,{0,true});});
    reject([&]{allocate({1,1},1,5,{8,false});});
    auto cube=allocate({4,4},24,3,{0,true}),volume=allocate({1,1},1,4,{8,false});
    pool.allowPublication(cube);
    ensure(commands.begin(0),"Missing volume slot");
    auto& graph=commands.graph();
    pool.begin(graph,0);
    auto id=pool.bind(volume);
    std::array<float,8> cells{1,2,3,4,5,6,7,8};
    auto bytes=std::as_bytes(std::span(cells));
    reject([&]{pool.view({id,Use::Sample},VK_IMAGE_VIEW_TYPE_2D_ARRAY);});
    reject([&]{pool.uploadImage({id,1,0,1,{},{},4,1},bytes.first(4));});
    reject([&]{pool.uploadImage({id,1,0,1,{},{},3,2},bytes.first(8));});
    reject([&]{pool.uploadImage({id,1},bytes.first(12));});
    pool.uploadImage({id,1},bytes.first(16));
    pool.uploadImage({id,1,0,1,{},{},2,1},bytes.last(4));
    auto slice=pool.readImage({id,1,0,1,{},{},1,3});
    const auto faces=pool.bind(cube);
    pool.clearColor(faces);
    auto bind=[](Id value,uint32_t mip,uint32_t levels,uint32_t first,uint32_t count){
        return Binding{value,Use::Sample,0,VK_WHOLE_SIZE,{VK_IMAGE_ASPECT_COLOR_BIT,mip,levels,first,count}};
    };
    reject([&]{pool.view(bind(faces,0,1,1,6),VK_IMAGE_VIEW_TYPE_CUBE);});
    reject([&]{pool.view(bind(faces,0,1,6,7),VK_IMAGE_VIEW_TYPE_CUBE_ARRAY);});
    reject([&]{pool.view(bind(faces,0,1,6,12),VK_IMAGE_VIEW_TYPE_CUBE);});
    reject([&]{pool.view(bind(faces,0,1,6,1),VK_IMAGE_VIEW_TYPE_3D);});
    const auto expected=pool.view(bind(faces,2,1,12,6),VK_IMAGE_VIEW_TYPE_CUBE);
    const auto publish=bind(faces,1,2,6,12);
    auto port=pool.sampleView(cube,publish,VK_IMAGE_VIEW_TYPE_CUBE_ARRAY);
    graph.task("Face range",Kind::Publish,{publish},[](VkCommandBuffer){});
    auto point=commands.commit("Volume depth");
    pool.submitted(point);
    auto lease=pool.retainOutput(cube,0);
    wait(d,point);
    ensure(commands.retire(0)&&pool.retire(0)&&commands.begin(0),"Volume completion");
    auto triplet=pool.read(slice);
    ensure(triplet.size()==12,"Volume slice size");
    check(triplet,0,2);check(triplet,1,8);check(triplet,2,4);

    consumer.begin(graph,0);
    Producer from{d.graphQueue(),{VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_WRITE_BIT},1,2,3,point};
    reject([&]{consumer.sampled(port,from,std::make_shared<int>(1));});
    auto bad=port;bad.extent.width=4;bad.extent.height=4;
    reject([&]{consumer.sampled(bad,from,lease);});
    const auto projected=consumer.sampled(port,from,lease);
    auto conflict=from;
    ++conflict.version;
    reject([&]{consumer.sampled(port,conflict,lease);});
    const auto alias=consumer.sampled(port,from,lease);
    ensure(alias.index==projected.index&&alias.epoch==projected.epoch,
           "Repeated publication lost its graph root");
    Resources other(d,1);
    other.begin(graph,0);
    reject([&]{other.sampled(port,from,lease);});
    reject([&]{consumer.view(bind(projected,0,1,12,6),VK_IMAGE_VIEW_TYPE_CUBE);});
    reject([&]{consumer.view(bind(projected,2,1,0,1),VK_IMAGE_VIEW_TYPE_2D);});
    auto sub=bind(projected,1,1,6,6);
    ensure(consumer.view(sub,VK_IMAGE_VIEW_TYPE_CUBE)==expected,"Relative cube range escaped publication");
    graph.task("Relative cube",Kind::Publish,{sub},[](VkCommandBuffer){});
    auto last=commands.commit("Relative view");
    consumer.submitted(last);other.submitted(last);lease.reset();
    ensure(pool.pinned(0),"Image reused before reader retirement");
    wait(d,last);
    ensure(commands.retire(0)&&consumer.retire(0)&&other.retire(0)&&!pool.pinned(0),"Retired view pinned producer");
}
void textures(Device& d,const Plan& plan,const std::filesystem::path& source){
    PipelineCache cache(d);
    Executor first(cache,plan,1),reader(cache,plan,1);
    ensure(first.costs().samplerBuilds==4&&reader.costs().samplerHits==4&&!reader.costs().samplerBuilds,
        "Samplers were not shared");
    auto variant=[&](float bias,float anisotropy){
        auto ir=plan.description();
        auto& args=std::get<wire::RenderDispatch>(ir.steps[1].value).kernel.args;
        auto& s=*std::ranges::find(args,"edge",&wire::RenderArgument::name)->sampling;
        s.bias=bias;s.anisotropy=anisotropy;
        return Plan::compile(std::move(ir),source);
    };
    auto& limits=d.props.limits;
    reject([&]{Executor bad(cache,variant(limits.maxSamplerLodBias+1,1),1);});
    reject([&]{Executor bad(cache,variant(0,limits.maxSamplerAnisotropy+1),1);});
    {
        auto aniso=std::min(4.f,limits.maxSamplerAnisotropy);
        if(!d.anisotropy)aniso=1;
        Executor changed(cache,variant(.25f,aniso),1);
        auto c=changed.costs();
        ensure(c.samplerBuilds==1&&c.samplerHits==3&&c.pipelineHits==2&&!c.pipelineBuilds,
               "Sampler changed an unrelated pipeline");
    }
    cache.clear();
    TextureStream cubes(d,plan,"probes",1),volume(d,plan,"volume",1);
    Commands commands(d,d.graphQueue(),1);
    std::vector<float> faces,cells;
    for(unsigned mip=0;mip<3;mip++){
        unsigned n=4>>mip;
        for(unsigned layer=0;layer<12;layer++)faces.insert(faces.end(),n*n,float(layer+1+20*mip));
        for(unsigned z=0;z<n;z++)cells.insert(cells.end(),n*n,float(z+1+10*mip));
    }
    auto probes=std::as_bytes(std::span(faces)),field=std::as_bytes(std::span(cells));
    ensure(cubes.bytes()==1008&&volume.bytes()==292,"Texture pack size");
    ensure(commands.begin(0),"Upload slot");
    auto& g=commands.graph();
    reject([&]{volume.record(g,1,field.first(288));});
    ensure(cubes.record(g,1,probes)&&volume.record(g,1,field),"Texture upload");
    auto point=commands.commit("Texture set");
    std::array<Input,2> inputs{cubes.publish(point),volume.publish(point)};
    auto damaged=inputs;
    damaged[1].sample.shape.depth=0;
    reject([&]{reader.inputReady(damaged[1]);});
    damaged=inputs;damaged[0].sample.scope.reset();
    reject([&]{reader.execute(0,damaged);});
    ensure(d.latest()==point.value,"Rejected texture advanced the queue");
    auto output=reader.execute(0,inputs).value();
    wait(d,output.point);
    auto values=reader.read(output,0).value();
    for(unsigned i=0;i<6;i++){
        check(values,i*4,float(27+i));check(values,i*4+1,float(21+i));
        check(values,i*4+2,float(47+i));check(values,i*4+3,float(47+i));
    }
    constexpr float tail[]={29,25,2,11,4,3,1,0,0,2,0,39};
    for(unsigned i=0;i<std::size(tail);i++)check(values,i+24,tail[i]);
    auto shape=reader.read(output,1).value();
    ensure(shape.size()==32,"Wrong volume mip size");
    for(unsigned i=0;i<8;i++)check(shape,i,float(i));
    ensure(commands.retire(0),"Upload did not retire");
    auto costs=reader.costs();
    auto second=reader.execute(0,inputs).value();
    wait(d,second.point);
    ensure(reader.read(second,0).value().size()==9*16&&reader.costs().descriptorWrites==costs.descriptorWrites&&
        reader.costs().resources.views==costs.resources.views,"Unchanged views recreated");
    std::printf("cube=12 mips=3 volume=292 subviews=2 samples=36 samplers=4 hits=4 writes=%llu views=%llu\n",
        costs.descriptorWrites,costs.resources.views);
}
}

int main(int argc,char** argv)try{
    ensure(argc==2,"Expected texture document");
    auto plan=Plan::load(argv[1]);
    ensure(plan.imageFeatures().cubeArray,"Missing cube capability");
    {
        Device disabled;
        disabled.init({},true,UINT32_MAX,14);
        ensure(!disabled.images.cubeArray,"Cube arrays enabled by default");
        reject([&]{Executor missing(disabled,plan,1);});
        disabled.destroy();
        ensure(!disabled.validationErrors&&!disabled.validationWarnings,"Disabled feature diagnostics");
    }
    Device d;
    DeviceBootstrap request;
    request.images=plan.imageFeatures();
    d.init(request,true,UINT32_MAX,14);
    ranges(d);
    textures(d,plan,argv[1]);
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Texture validation diagnostics");
    return 0;
}catch(const std::exception& e){std::fprintf(stderr,"Textures: %s\n",e.what());return 1;}
