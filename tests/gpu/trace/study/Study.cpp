#include "gpu/Device.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "renderer/Plan.hpp"
#include "../../compute/Timer.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using render::Executor;
using render::Plan;
using Clock=std::chrono::steady_clock;
using Path=std::filesystem::path;
constexpr uint32_t gridCode[]{
#include "studyGrid.inc"
};
constexpr uint32_t lightCode[]{
#include "studyLight.inc"
};
constexpr uint32_t width=1024,height=512,columns=width/4,rows=height/4;
constexpr uint32_t vertices=columns*rows*6;
constexpr std::array outputs{Use::StorageWrite};
constexpr std::array row{0u};
using Ticks=std::array<uint64_t,2>;
using Words=std::array<uint32_t,4>;
struct Measurement {
    uint32_t index;
    double total,submit,wait,producer,lighting,overlap;
    uint64_t version,upload;
};
double ms(Clock::time_point start,Clock::time_point end){
    return std::chrono::duration<double,std::milli>(end-start).count();
}
struct Lane {
    Device& d;
    Graph graph;
    Resources pool;
    std::unique_ptr<test::Timer> timer;
    VkCommandPool commands{};
    VkCommandBuffer cmd{};
    TimelinePoint point{};
    Lane(Device& device,Queue queue,bool ticks):d(device),graph(queue),pool(device,1,queue){
        if(ticks)timer=std::make_unique<test::Timer>(d);
        VkCommandPoolCreateInfo create{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        create.queueFamilyIndex=queue.family;
        STUDIO_VK(vkCreateCommandPool(d.dev,&create,nullptr,&commands));
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool=commands;
        alloc.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(d.dev,&alloc,&cmd));
    }
    ~Lane(){
        if(point)d.finish(point);
        vkDestroyCommandPool(d.dev,commands,nullptr);
    }
    void begin(){
        graph.reset();
        pool.begin(graph,0);
        if(timer)timer->stamp(graph,false);
    }
    void submit(){
        if(timer)timer->stamp(graph,true);
        graph.compile();
        STUDIO_VK(vkResetCommandPool(d.dev,commands,0));
        VkCommandBufferBeginInfo start{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        start.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        STUDIO_VK(vkBeginCommandBuffer(cmd,&start));
        graph.record(cmd);
        STUDIO_VK(vkEndCommandBuffer(cmd));
        QueueBatch batch{.source="ray-study",.command=cmd,.graph=&graph};
        STUDIO_VK(d.submit(batch,point));
        pool.submitted(point);
    }
    void retire(){
        ensure(pool.retire(0),"Consumer completed without the producer");
        point={};
    }
    Ticks timestamps()const{
        Ticks values{};
        STUDIO_VK(vkGetQueryPoolResults(d.dev,timer->pool,0,2,sizeof(values),values.data(),8,VK_QUERY_RESULT_64_BIT));
        ensure(values[1]>=values[0],"Unordered timestamp");
        return values;
    }
};
void verify(Executor& renderer,render::Receipt receipt,float z,std::ofstream& images){
    auto pixels=renderer.read(receipt,0).value();
    ensure(pixels.size()==width*height*4,"Incorrect ray image size");
    const uint32_t depth=uint32_t(z*32);
    for(size_t i=0;i<pixels.size();i+=4){
        uint32_t sample{};
        std::memcpy(&sample,pixels.data()+i,4);
        ensure((sample>>24)==depth&&(sample&0xffffff),"Missing light, incorrect triangle or stale geometry");
    }
    images.write(reinterpret_cast<const char*>(pixels.data()),pixels.size());
    ensure(images.good(),"Failed to preserve output pixels");
}
void run(Device& d,Queue owner,const Plan& plan,std::string_view mode,std::string_view pass,const Path& out,
         uint32_t warmup,uint32_t frames){
    const bool check=pass=="verify",ticks=pass=="ticks";
    const bool reuse=mode=="fixed";
    const bool moving=!reuse&&mode!="static";
    const bool update=moving&&mode!="rebuild";
    const auto labels=plan.rayRequirements();
    ensure(!labels.query&&labels.trace&&!labels.indirect&&plan.description().outputs[0].readback==check,
           "Wrong ray study program");
    const auto geometry=plan.accelerationInput("geometry"),lighting=plan.input("lighting");
    Lane build(d,owner,ticks),light(d,d.graphQueue(),ticks);
    const auto stream=build.pool.buffer(16*vertices,bufferUsage(Use::StorageWrite)|bufferUsage(Use::BuildInput),
                                        moving?Owner::Slot:Owner::Persistent,"Triangle grid");
    const auto field=light.pool.buffer(width*height*4,bufferUsage(Use::StorageWrite),Owner::Slot,"Light field");
    light.pool.allowPublication(field);
    FrameDispatch grid(Pipeline(d.dev,d.props.limits,Module{gridCode,"makeGrid",{64,1,1},outputs,16}));
    FrameDispatch illuminate(Pipeline(d.dev,d.props.limits,Module{lightCode,"lightField",{8,8,1},outputs,16}));
    VkAccelerationStructureInstanceKHR instance{};
    for(uint32_t k=0;k<3;++k)instance.transform.matrix[k][k]=1;
    instance.instanceCustomIndex=17;
    instance.mask=1;
    RayScene scene(d,build.pool,vertices,16,std::span(&instance,1),update?RayGeometry::Deforming:RayGeometry::Fixed);
    Executor renderer(d,plan,1);
    std::vector<Measurement> measured;
    measured.reserve(frames);
    std::ofstream images;
    if(check)images.open(out/"pixels.bin",std::ios::binary);
    const double period=1e-6*d.props.limits.timestampPeriod;
    const uint32_t count=warmup+frames;
    for(uint32_t frame=0;frame<count;++frame){
        const float z=moving?3.f+.25f*(frame%8):3.f;
        const bool produce=!reuse||!frame;
        const auto start=Clock::now();
        if(produce){
            build.begin();
            const auto mesh=build.pool.bind(stream);
            if(moving||!frame){
                const std::array fields{Binding{mesh,Use::StorageWrite}};
                grid.add(build.graph,"Grid deformation",fields,row,Words{columns,rows,std::bit_cast<uint32_t>(z),0},
                         {columns*rows/64,1,1});
            }
            if(update&&frame)scene.update(build.graph,{mesh,Use::BuildInput});
            else scene.build(build.graph,{mesh,Use::BuildInput});
            build.submit();
        }
        light.begin();
        const auto colors=light.pool.bind(field);
        const std::array fields{Binding{colors,Use::StorageWrite}};
        illuminate.add(light.graph,"Evaluate lights",fields,row,Words{width,height,32,0},{width/8,height/8,1});
        const auto view=light.graph.resolve({colors,Use::StorageRead});
        light.submit();
        auto launch=[&]{
            Producer produced{d.graphQueue(),{VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT},
                              frame+1,view.identity,view.identity,light.point};
            const render::Input input{lighting,view,produced,light.pool.retainOutput(field,0),{},wire::RenderSemantic::Data,
                                      render::Select::Submitted};
            const render::AccelerationInput root{geometry,scene.view()};
            return renderer.execute(0,std::span(&input,1),std::span(&root,1)).value();
        };
        const auto receipt=launch();
        const auto submitted=Clock::now();
        STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
        ensure(renderer.ready(receipt),"Trace failed to retire");
        light.retire();
        if(produce)build.retire();
        const auto end=Clock::now();

        const auto published=scene.publication().version;
        ensure(published==(reuse?1:frame+1)&&!scene.busy(),"Missing version or leaked reader");
        if(check)verify(renderer,receipt,z,images);
        if(frame<warmup)continue;
        Measurement m{frame,ms(start,end),ms(start,submitted),ms(submitted,end),-1,-1,-1,
                      published,build.pool.stats().uploadBytes};
        if(ticks){
            const auto work=light.timestamps();
            m.lighting=period*(work[1]-work[0]);
            if(produce){
                const auto as=build.timestamps();
                const auto first=std::max(as[0],work[0]),last=std::min(as[1],work[1]);
                m.producer=period*(as[1]-as[0]);
                m.overlap=period*(last>first?last-first:0);
            }else m.producer=m.overlap=0;
        }
        measured.push_back(m);
    }
    const auto cost=renderer.costs();
    ensure(cost.traces==count&&!cost.resources.uploadBytes&&!cost.resources.copiedBytes&&
           cost.resources.readbackBytes==(check?uint64_t(count)*width*height*4:0)&&
           build.pool.stats().uploadBytes==sizeof(instance)*(reuse?1:count),"Unexpected transfers");
    std::ofstream csv(out/"samples.csv");
    csv<<"index,frame_ms,submit_ms,wait_ms,producer_ms,light_ms,overlap_ms,version,upload_bytes\n";
    csv.precision(10);
    for(const auto& r:measured)
        csv<<r.index<<','<<r.total<<','<<r.submit<<','<<r.wait<<','<<r.producer<<','<<r.lighting<<','<<r.overlap
           <<','<<r.version<<','<<r.upload<<'\n';
    ensure(csv.good(),"Failed to save measurements");
    std::cout<<"mode="<<mode<<" pass="<<pass<<" queue="<<owner.family<<" peer="<<(owner.handle!=d.queue)
             <<" triangles="<<vertices/3<<" rays="<<width*height<<" warmup="<<warmup<<" measured="<<frames
             <<" uploads="<<build.pool.stats().uploadBytes<<" readback="<<cost.resources.readbackBytes
             <<" backing="<<scene.storageBytes()<<" scratch="<<scene.scratchBytes()
             <<" final_version="<<scene.publication().version<<'\n';
}
bool canTime(Device& d,Queue owner){
    uint32_t count{};
    vkGetPhysicalDeviceQueueFamilyProperties(d.gpu,&count,nullptr);
    std::vector<VkQueueFamilyProperties> props(count);
    vkGetPhysicalDeviceQueueFamilyProperties(d.gpu,&count,props.data());
    return d.calibratedClock!=CalibratedClock::None&&d.timestampBits==64&&props.at(owner.family).timestampValidBits==64;
}
}
int main(int argc,char** argv)try{
    ensure(argc==7,"Expected plan, route, pass, results directory, warmup and frame count");
    const auto plan=Plan::load(argv[1]);
    const std::string_view mode=argv[2],pass=argv[3];
    const auto warmup=std::stoul(argv[5]),frames=std::stoul(argv[6]);
    ensure(warmup<=65536&&frames>0&&frames<=65536,"Invalid frame counts");
    ensure(pass=="verify"||pass=="ticks"||pass=="time"||pass=="api","Unknown measurement type");
    DeviceBootstrap boot;
    boot.rayTracing=true;
    using Route=DeviceBootstrap::ComputeQueue;
    if(mode=="peer")boot.computeQueue=Route::SameFamily;
    else if(mode=="dedicated")boot.computeQueue=Route::Dedicated;
    else ensure(mode=="update"||mode=="rebuild"||mode=="fixed"||mode=="static","Unknown build route");
    Device d;
    d.init(boot,pass=="verify",UINT32_MAX,14);
    const auto owner=mode=="peer"||mode=="dedicated"?d.computeQueue():d.graphQueue();
    const bool available=owner.handle&&d.graphQueue().rayTracingPipeline&&(pass!="ticks"||canTime(d,owner));
    if(available)run(d,owner,plan,mode,pass,argv[4],uint32_t(warmup),uint32_t(frames));
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Unexpected ray study validation diagnostics");
    return available?0:77;
}catch(const std::exception& error){
    std::cerr<<"Ray study: "<<error.what()<<'\n';
    return 1;
}
