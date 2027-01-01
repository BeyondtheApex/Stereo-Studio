#include "gpu/compute/Draw.hpp"
#include "gpu/compute/Visibility.hpp"
#include "../TestFrame.hpp"
#include "../StereoTriangle.hpp"
#include "Timer.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using namespace studio::gpu::test;
using U=std::uint32_t;
using Item=std::array<U,2>;
using Sphere=std::array<float,4>;
using Clock=std::chrono::steady_clock;
constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr auto from=VK_BUFFER_USAGE_TRANSFER_SRC_BIT,to=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr auto vertex=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
constexpr auto indirect=VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
constexpr VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkExtent2D size{64,64};
constexpr auto color=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr auto loadAccess=Use::StorageRead,storeAccess=Use::StorageWrite;
constexpr U limitGroups=2;
enum class Mode { Verify, Full, Compact };

struct Graphics {
    Device& vk;
    VkDescriptorSetLayout layout{};
    VkDescriptorPool pool{};
    std::array<VkDescriptorSet,limitGroups> sets{};
    std::optional<StereoTriangle> pipeline;
    explicit Graphics(Device& device):vk(device){}
    ~Graphics(){
        pipeline.reset();
        if(pool)vkDestroyDescriptorPool(vk.dev,pool,nullptr);
        if(layout)vkDestroyDescriptorSetLayout(vk.dev,layout,nullptr);
    }
    void create(){
        std::array<VkDescriptorSetLayoutBinding,2> fields{};
        for(U i=0;i<2;++i)fields[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr};
        VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.bindingCount=2;
        info.pBindings=fields.data();
        STUDIO_VK(vkCreateDescriptorSetLayout(vk.dev,&info,nullptr,&layout));
        VkDescriptorPoolSize counts{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2*limitGroups};
        VkDescriptorPoolCreateInfo create{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        create.maxSets=limitGroups;create.poolSizeCount=1;create.pPoolSizes=&counts;
        STUDIO_VK(vkCreateDescriptorPool(vk.dev,&create,nullptr,&pool));
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool=pool;alloc.descriptorSetCount=1;alloc.pSetLayouts=&layout;
        for(auto& set:sets)STUDIO_VK(vkAllocateDescriptorSets(vk.dev,&alloc,&set));
        VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkVertexInputBindingDescription stream{0,sizeof(Item),VK_VERTEX_INPUT_RATE_INSTANCE};
        const VkVertexInputAttributeDescription item{0,0,VK_FORMAT_R32G32_UINT,0};
        input.vertexBindingDescriptionCount=input.vertexAttributeDescriptionCount=1;
        input.pVertexBindingDescriptions=&stream;
        input.pVertexAttributeDescriptions=&item;
        pipeline.emplace(vk).create(format,"visibility.Vertex.spv","visibility.Fragment.spv",{layout,&input,true});
    }
    void prepare(U group,const Graph& graph,const VisibilityBindings& bindings){
        std::array sources{bindings.spheres,bindings.planes};
        std::array<VkDescriptorBufferInfo,2> infos{};
        std::array<VkWriteDescriptorSet,2> writes{};
        for(U i=0;i<2;++i){
            auto view=graph.resolve(sources[i]);
            infos[i]={view.handle,view.offset,view.bytes};
            auto& w=writes[i];w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet=sets.at(group);w.dstBinding=i;w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.descriptorCount=1;w.pBufferInfo=&infos[i];
        }
        vkUpdateDescriptorSets(vk.dev,2,writes.data(),0,nullptr);
    }
    void render(Graph& g,Resources& resources,U group,Id target,const VisibilityBindings& v,
                Id identity,U fullCount,std::optional<DrawCommand> draw){
        std::array<Binding,7> uses{{{target,Use::Color},v.spheres,v.planes,
                                    {draw?v.visible.resource:identity,Use::Vertex}}};
        size_t count=4;
        if(draw)draw->reads([&](Binding b){uses[count++]=b;});
        const auto items=g.resolve(uses[3]);
        const auto view=resources.view(uses[0],VK_IMAGE_VIEW_TYPE_2D_ARRAY);
        g.task(draw?"Compact stereo":"Unculled stereo",Kind::Graphics,std::span(uses).first(count),
               [this,view,group,items,draw,fullCount](VkCommandBuffer cmd){
            pipeline->record(cmd,view,size,[&](VkCommandBuffer c){
                vkCmdBindDescriptorSets(c,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline->layout,0,1,
                                        &sets[group],0,nullptr);
                vkCmdBindVertexBuffers(c,0,1,&items.handle,&items.offset);
                if(draw)draw->record(c);
                else vkCmdDraw(c,3,fullCount,0,0);
            });
        });
    }
};

struct Projection {
    std::vector<Sphere> planes;
    std::vector<Item> expected;
    U status{},accepted{};
    Projection(std::span<const Sphere> spheres,std::span<const float> centers,U capacity,
               std::optional<float> radius){
        for(float center:centers){
            if(!std::isfinite(center))status|=4;
            const Sphere frustum[]{{1,0,0,1-center},{-1,0,0,1+center},{0,1,0,1},
                                   {0,-1,0,1},{0,0,1,0},{0,0,-1,1}};
            planes.insert(planes.end(),std::begin(frustum),std::end(frustum));
        }
        // Independent box intervals in double precision.
        for(U i=0;i<spheres.size();++i){
            auto [x,y,z,w]=spheres[i];
            double r=radius.value_or(w);
            if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z)||!std::isfinite(r)||r<0){
                status|=2;continue;
            }
            U mask=0;
            for(U eye=0;eye<centers.size();++eye){
                double center=centers[eye];
                if(x+r>=center-1&&x-r<=center+1&&y+r>=-1&&y-r<=1&&z+r>=0&&z-r<=1)
                    mask|=1u<<eye;
            }
            if(mask)expected.push_back({i,mask});
        }
        if(expected.size()>capacity)status|=1;
        if(status)expected.clear();
        accepted=U(expected.size());
        expected.resize(capacity);
    }
};
struct Group {
    VisibilityLimits limits;
    Projection projection;
    U planes,masks,blocks,items,args,status,checked,directImage,compactImage;
    std::optional<Visibility> visibility;
    std::optional<DrawGuard> guard;
    ReadTicket list{},errors{},check{},before{},after{};
    Group(Resources& pool,std::span<const Sphere> spheres,std::span<const float> centers,
          U capacity,std::optional<float> radius):
        limits{U(spheres.size()),capacity,U(centers.size()),3,0,radius},
        projection(spheres,centers,capacity,radius){
        auto shape=visibilityStorage(limits);
        planes=pool.buffer(shape.planes,storage|to,Owner::Static);
        masks=pool.buffer(shape.masks,storage);
        blocks=pool.buffer(shape.blocks,storage);
        items=pool.buffer(shape.visible,storage|vertex|from);
        args=pool.buffer(shape.command,storage);
        status=pool.buffer(shape.status,storage|from);
        checked=pool.buffer(24,storage|indirect|from);
        directImage=pool.image(size,format,color,2);
        compactImage=pool.image(size,format,color,2);
    }
    bool stereo()const{return limits.views==2&&!limits.uniformRadius&&projection.status<2;}
    void verify(Resources& pool,bool reverse)const{
        auto flag=[&](ReadTicket t){
            U value{};
            auto bytes=pool.read(t);
            ensure(bytes.size()==4,"wrong status range");
            std::memcpy(&value,bytes.data(),4);
            return value;
        };
        ensure(flag(errors)==projection.status,"incorrect visibility status");
        ensure(flag(check)==0,"visibility generated an unsafe draw");
        auto output=pool.read(list);
        ensure(output.size()==limits.capacity*sizeof(Item),"wrong list capacity");
        for(U i=0;i<limits.capacity;++i){
            Item actual{};
            std::memcpy(actual.data(),output.data()+i*sizeof(Item),sizeof(Item));
            if(actual!=projection.expected[i])
                throw std::runtime_error("unstable visibility or wrong view mask at "+std::to_string(i)+
                                         " of "+std::to_string(limits.count));
        }
        if(!stereo())return;
        auto a=pool.read(before),b=pool.read(after);
        ensure(a.size()==size.width*size.height*2*4&&a.size()==b.size(),"stereo size changed");
        auto changed=std::memcmp(a.data(),b.data(),a.size())!=0;
        auto clear=[](std::span<const std::byte> data){
            return std::ranges::all_of(data,[](auto byte){return byte==std::byte{};});
        };
        if(projection.status&1){
            ensure(clear(b)&&!clear(a),"overflow displayed a partial scene");
        }else if(reverse){
            ensure(changed,"blend test cannot detect reversed source order");
        }else{
            ensure(!changed,"compaction changed a stereo pixel");
            if(!projection.accepted)ensure(clear(a),"empty frame was not clear");
        }
    }
};
struct Metrics {
    double gpu{},prepare{},recordSubmit{},wait{};
    U tasks{},buffers{};
};
double micros(Clock::time_point a,Clock::time_point b){return std::chrono::duration<double,std::micro>(b-a).count();}
struct World {
    Graphics& graphics;
    const VisibilityKernels& kernels;
    const DrawValidator& validator;
    Resources pool;
    Timer timer;
    std::vector<Sphere> spheres;
    std::vector<Item> identity;
    std::vector<Group> groups;
    U source,full;
    bool reversed{};
    Frame frame;
    World(Graphics& graphics,const VisibilityKernels& kernels,const DrawValidator& validator,
          std::vector<Sphere> data,bool reverse=false):
        graphics(graphics),kernels(kernels),validator(validator),pool(graphics.vk,1),timer(graphics.vk),
        spheres(std::move(data)),identity(std::max(size_t(1),spheres.size())),reversed(reverse),frame(graphics.vk){
        for(U i=0;i<spheres.size();++i)identity[i]={i,3};
        if(reverse)std::ranges::reverse(identity);
        source=pool.buffer(identity.size()*sizeof(Sphere),storage|to,Owner::Static);
        full=pool.buffer(identity.size()*sizeof(Item),vertex|to,Owner::Static);
    }
    void group(std::vector<float> centers={-.5f,.5f},U capacity=0,std::optional<float> radius={}){
        ensure(groups.size()<limitGroups,"fixture camera group limit");
        groups.emplace_back(pool,spheres,centers,capacity?capacity:U(identity.size()),radius);
    }
    Metrics run(Mode mode){
        auto begin=Clock::now();
        auto& g=frame.graph;
        g.reset();
        pool.begin(g,0);
        auto input=pool.bind(source);
        if(pool.needsInitialization(source)){
            const std::array<Sphere,1> empty{};
            if(spheres.empty())pool.upload(input,std::as_bytes(std::span(empty)));
            else pool.upload(input,std::as_bytes(std::span(spheres)));
        }
        Id all{};
        if(mode!=Mode::Compact){
            all=pool.bind(full);
            if(pool.needsInitialization(full))pool.upload(all,std::as_bytes(std::span(identity)));
        }
        timer.stamp(g,false);
        for(U i=0;i<groups.size();++i){
            auto& b=groups[i];
            auto planes=pool.bind(b.planes);
            if(pool.needsInitialization(b.planes))
                pool.upload(planes,std::as_bytes(std::span(b.projection.planes)));
            VisibilityBindings fields{};
            fields.spheres={input,loadAccess};
            fields.planes={planes,loadAccess};
            if(mode!=Mode::Full){
                fields.masks={pool.bind(b.masks),storeAccess};
                fields.blocks={pool.bind(b.blocks),storeAccess};
                fields.visible={pool.bind(b.items),storeAccess};
                fields.command={pool.bind(b.args),storeAccess};
                fields.status={pool.bind(b.status),storeAccess};
                const Binding raw{fields.command.resource,Use::Indirect};
                const Binding checked{pool.bind(b.checked),Use::StorageWrite};
                if(!b.visibility){
                    graphics.prepare(i,g,fields);
                    b.visibility.emplace(kernels,g,fields,b.limits);
                    b.guard.emplace(validator,g,raw,checked,DrawLimits{3,b.limits.capacity});
                }
                b.visibility->add(g,fields);
                const auto draw=b.guard->add(g,std::array{raw,checked});
                if(b.stereo()){
                    auto id=pool.bind(b.compactImage);
                    graphics.render(g,pool,i,id,fields,{},0,draw);
                    if(mode==Mode::Verify)b.after=pool.readImage({id});
                }
                if(mode==Mode::Verify){
                    b.list=pool.readback(fields.visible.resource);
                    b.errors=pool.readback(fields.status.resource);
                    b.check=pool.readback(draw.status.resource,draw.status.bytes,draw.status.offset);
                }
            }
            if(mode!=Mode::Compact&&b.stereo()){
                auto id=pool.bind(b.directImage);
                graphics.render(g,pool,i,id,fields,all,b.limits.count,{});
                if(mode==Mode::Verify)b.before=pool.readImage({id});
            }
        }
        timer.stamp(g,true);
        auto prepared=Clock::now();
        frame.submit(pool);
        auto submitted=Clock::now();
        frame.finish(pool,0);
        auto ready=Clock::now();
        if(mode==Mode::Verify)for(auto& b:groups)b.verify(pool,reversed);
        return {timer.readUs(),micros(begin,prepared),micros(prepared,submitted),micros(submitted,ready),
                g.stats().tasks,g.stats().bufferBarriers};
    }
};

std::vector<Sphere> generated(U count,U every){
    std::vector<Sphere> data(count);
    for(U i=0;i<count;++i){
        bool visible=every&&i%every==0;
        float x=float((i*37u)%161u)/64.f-1.25f;
        float y=float((i*73u)%121u)/64.f-.9375f;
        data[i]={visible?x:4.f,y,.5f,.046875f};
    }
    return data;
}
void admission(Device& device,const VisibilityKernels& kernels){
    const VisibilityLimits bounds{1,1,1,3};
    const VkDeviceSize stride=std::max<VkDeviceSize>(256,device.props.limits.minStorageBufferOffsetAlignment);
    Resources pool(device,1);
    Graph graph(queue(device));
    auto allocation=pool.buffer(8*stride,storage);
    pool.begin(graph,0);
    auto id=pool.bind(allocation);
    auto field=[&](U i,VkDeviceSize bytes){return Binding{id,i<2?loadAccess:storeAccess,i*stride,bytes};};
    const VisibilityBindings views{field(0,16),field(1,96),field(2,4),field(3,16),field(4,8),
                                   field(5,16),field(6,4)};
    auto broken=views;
    broken.status.offset=views.command.offset;
    rejects([&]{Visibility v(kernels,graph,broken,bounds);},"status aliases command");
    broken=views;
    broken.visible.bytes=4;
    rejects([&]{Visibility v(kernels,graph,broken,bounds);},"undersized visible list");
    broken=views;
    broken.masks.use=loadAccess;
    rejects([&]{Visibility v(kernels,graph,broken,bounds);},"wrong access");
    Visibility valid(kernels,graph,views,bounds);
    broken=views;
    broken.spheres.offset=7*stride;
    rejects([&]{valid.add(graph,broken);},"rebound visibility allocation");
    valid.add(graph);
    rejects([&]{graph.compile();},"uninitialized visibility inputs");
    pool.cancel();

    auto invalid=bounds;
    invalid.capacity=0;
    rejects([&]{visibilityStorage(invalid);},"zero output capacity");
    invalid=bounds;
    invalid.uniformRadius=-1.0f;
    rejects([&]{visibilityStorage(invalid);},"negative override radius");
    auto large=bounds;
    large.count=UINT32_MAX;
    ensure(visibilityStorage(large).spheres==16ull*UINT32_MAX,"size arithmetic wrapped");
}

struct Suite {
    Graphics& graphics;
    VisibilityKernels& kernels;
    DrawValidator& validator;
    U checks{},groups{};
    void verify(std::vector<Sphere> input,U capacity=0,bool reverse=false){
        World world(graphics,kernels,validator,std::move(input),reverse);
        world.group({-.5f,.5f},capacity);
        world.run(Mode::Verify);
        ++checks;++groups;
    }
    void functional(){
        verify({});
        verify({{0,0,.5f,.375f},{0,0,.5f,.375f}});
        verify({{0,0,.5f,.375f},{0,0,.5f,.375f}},0,true); // sensitivity to order
        verify({{0,0,.5f,.375f},{0,0,.5f,.375f}},1); // overflow
        verify(generated(65,0));
        for(U n:{1u,31u,32u,33u,63u,64u,65u,8191u,8192u,8193u,65537u})verify(generated(n,3));
        verify(generated(65,1),256);
        const float invalid=std::numeric_limits<float>::quiet_NaN();
        verify({{invalid,0,.5f,.25f}});
        verify({{0,0,.5f,-1.f}});
        {
            World world(graphics,kernels,validator,
                        {{-1,0,.5f,.25f},{1,0,.5f,.25f},{0,0,.5f,.5f},{2,0,.5f,.25f},
                         {1.75f,0,.5f,.25f},{0,1.5f,.5f,.5f},{0,0,-.25f,.25f},{0,0,1.25f,.25f}});
            world.group();
            world.group({1.5f,2.5f});
            for(U i=0;i<4;++i){world.run(Mode::Verify);++checks;groups+=2;}
        }
        {
            World world(graphics,kernels,validator,{{0,0,.5f,0},{2,0,.5f,99}});
            std::vector<float> many(32,8.f);
            many[31]=0;
            world.group(many,2,.125f);
            world.group({0},2,.125f);
            world.run(Mode::Verify);++checks;groups+=2;
        }
        {
            World world(graphics,kernels,validator,{{0,0,.5f,.25f}});
            world.group({invalid,.5f});
            world.run(Mode::Verify);++checks;++groups;
        }
        VisibilityLimits valid{2,2,2,3};
        for(U views:{0u,33u}){
            auto bad=valid;bad.views=views;
            rejects([&]{visibilityStorage(bad);},"invalid camera count accepted");
        }
        valid.firstVertex=UINT32_MAX;
        rejects([&]{visibilityStorage(valid);},"wrapping vertex span accepted");
        std::cout<<"verified_frames="<<checks<<" camera_groups="<<groups<<" command_readbacks=0\n";
    }
    void timing(U count,U every){
        World world(graphics,kernels,validator,generated(count,every));
        world.group();
        world.run(Mode::Verify);
        auto report=[&](const char* mode,std::vector<Metrics>& samples){
            auto median=[&](auto member){
                std::ranges::sort(samples,{},member);
                return samples[samples.size()/2].*member;
            };
            std::cout<<mode<<" count="<<count<<" every="<<every<<" visible="<<world.groups[0].projection.accepted
                     <<" samples="<<samples.size()<<" gpu_us="<<median(&Metrics::gpu)
                     <<" prepare_us="<<median(&Metrics::prepare)<<" record_submit_us="<<median(&Metrics::recordSubmit)
                     <<" wait_us="<<median(&Metrics::wait)<<" tasks="<<median(&Metrics::tasks)
                     <<" barriers="<<median(&Metrics::buffers)<<" allocated="<<world.pool.stats().allocatedBytes
                     <<" cache_hits="<<world.frame.graph.stats().cacheHits<<'\n';
        };
        std::vector<Metrics> direct,compact;
        auto start=world.pool.stats();
        for(U i=0;i<37;++i)for(U pass=0;pass<2;++pass){
            bool full=(i+pass)%2==0;
            auto sample=world.run(full?Mode::Full:Mode::Compact);
            if(i>=4)(full?direct:compact).push_back(sample);
        }
        auto end=world.pool.stats();
        ensure(start.readbackBytes==end.readbackBytes&&start.uploadBytes==end.uploadBytes&&
               start.allocations==end.allocations,"timed visibility used staging or new allocations");
        report("full",direct);report("compact",compact);
        world.run(Mode::Verify);
    }
};

void run(Device& vk,bool timing){
    Graphics graphics(vk);graphics.create();
    VisibilityKernels kernels(vk.dev,vk.props.limits);
    DrawValidator validator(vk.dev,vk.props.limits);
    admission(vk,kernels);
    Suite suite{graphics,kernels,validator};
    suite.functional();
    if(timing){
        for(U count:{65u,4099u,65536u,262144u})suite.timing(count,8);
        for(U every:{0u,2u,1u})suite.timing(65536,every);
    }
}
} // namespace

int main(int argc,char** argv)try{
    const bool timing=argc==2&&std::string_view(argv[1])=="--timing";
    studio::ensure(argc==1||timing,"expected --timing or no arguments");
    studio::Device vk;
    vk.init({},!timing,UINT32_MAX,14);
    run(vk,timing);
    vk.destroy();
    studio::ensure(!vk.validationErrors&&!vk.validationWarnings,"Vulkan diagnostics during visibility");
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
