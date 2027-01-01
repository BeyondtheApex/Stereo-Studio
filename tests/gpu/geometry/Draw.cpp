#include "Pipeline.hpp"
#include "gpu/graph/Resources.hpp"
#include "../compute/Timer.hpp"
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace geo {
using namespace studio::gpu;
using Clock=std::chrono::steady_clock;
using Path=std::filesystem::path;
struct Observation {
    uint32_t index{};
    double frame{},prepare{},record{},submit{},wait{},gpu{};
};
double ms(Clock::time_point start,Clock::time_point end){
    return std::chrono::duration<double,std::milli>(end-start).count();
}
struct Draw {
    Device& d;
    const Features& features;
    Graph graph;
    Resources pool;
    Pipeline pipeline;
    std::unique_ptr<test::Timer> timer;
    Resources::Index textures{},target{};
    VkCommandPool commands{};
    VkCommandBuffer cmd{};
    TimelinePoint point{};
    Draw(Device& device,const Features& f,bool ticks):
        d(device),features(f),graph(device.graphQueue()),pool(device,1),pipeline(device,f){
        if(ticks)timer=std::make_unique<test::Timer>(d);
        textures=pool.image({1,1},format,VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                            count,1,VK_SAMPLE_COUNT_1_BIT,Owner::Static,"Material palettes");
        target=pool.image(extent,format,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        VkCommandPoolCreateInfo create{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        create.queueFamilyIndex=d.family;
        STUDIO_VK(vkCreateCommandPool(d.dev,&create,nullptr,&commands));
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool=commands;
        alloc.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(d.dev,&alloc,&cmd));
    }
    ~Draw(){
        if(point)d.finish(point);
        vkDestroyCommandPool(d.dev,commands,nullptr);
    }
    void palette(Id image){
        std::array<uint32_t,count> colors{};
        for(uint32_t i=0;i<count;i++)colors[i]=pixel(i)|0xff000000;
        pool.uploadImage({image},std::as_bytes(std::span(colors)));
        std::vector<VkImageView> views;
        if(features.layer)views.push_back(pool.view({image,Use::Sample},VK_IMAGE_VIEW_TYPE_2D_ARRAY));
        else for(uint32_t layer=0;layer<count;++layer){
            Binding b{image,Use::Sample};
            b.subresources={VK_IMAGE_ASPECT_COLOR_BIT,0,1,layer,1};
            views.push_back(pool.view(b,VK_IMAGE_VIEW_TYPE_2D));
        }
        pipeline.prepare(views);
    }
    void verify(ReadTicket ticket,uint32_t width,std::ofstream& out){
        const auto bytes=pool.read(ticket);
        ensure(bytes.size()==edge*edge*4,"Incorrect image extent");
        for(uint32_t y=0;y<edge;++y)for(uint32_t x=0;x<edge;++x){
            const uint32_t cell=(y*width/edge)*width+x*width/edge;
            uint32_t actual{};
            std::memcpy(&actual,bytes.data()+4*(y*edge+x),4);
            ensure(actual==pixel(material(cell,width)),"Incorrect geometry coverage, color or material");
        }
        out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
        ensure(out.good(),"Unable to preserve pixel evidence");
    }
    Observation frame(uint32_t index,uint32_t width,std::ofstream& pixels){
        const auto start=Clock::now();
        graph.reset();
        pool.begin(graph,0);
        const auto image=pool.bind(textures);
        if(!index)palette(image);
        const auto output=pool.bind(target);
        const auto view=pool.view({output,Use::Color},VK_IMAGE_VIEW_TYPE_2D);
        if(timer)timer->stamp(graph,false);
        // All texture loads are in the fragment shader. Geometry generation
        // consumes only push constants and built-in invocation indices.
        graph.task("Material tiles",features.mesh?Kind::Mesh:Kind::Graphics,{{image,Use::Sample},{output,Use::Color}},
                   [this,view,width](VkCommandBuffer cmd){pipeline.render(cmd,view,width);});
        if(timer)timer->stamp(graph,true);
        ReadTicket ticket;
        if(pixels.is_open())ticket=pool.readImage({output});
        graph.compile();
        const auto prepared=Clock::now();
        STUDIO_VK(vkResetCommandPool(d.dev,commands,0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
        graph.record(cmd);
        STUDIO_VK(vkEndCommandBuffer(cmd));
        const auto recorded=Clock::now();
        QueueBatch batch{.source="geometry-study",.command=cmd,.graph=&graph};
        STUDIO_VK(d.submit(batch,point));
        pool.submitted(point);
        const auto sent=Clock::now();
        STUDIO_VK(d.wait(point,20'000'000'000ull));
        ensure(pool.retire(0),"Completed slot unavailable");
        point={};
        const auto retired=Clock::now();
        if(pixels.is_open())verify(ticket,width,pixels);
        return {index,ms(start,retired),ms(start,prepared),ms(prepared,recorded),ms(recorded,sent),
                ms(sent,retired),timer?timer->readUs()/1000.0:-1.0};
    }
    void run(Mode mode,Mode pass,const Path& out,uint32_t width,uint32_t warmup,uint32_t frames){
        const bool verify=pass=="verify";
        std::ofstream pixels;
        if(verify){
            pixels.open(out/"pixels.bin",std::ios::binary);
            ensure(pixels.good(),"Cannot create pixel evidence");
        }
        std::vector<Observation> rows;
        rows.reserve(frames);
        for(uint32_t i=0;i<warmup+frames;++i){
            const auto result=frame(i,width,pixels);
            if(i>=warmup)rows.push_back(result);
        }
        const auto& usage=pool.stats();
        ensure(usage.uploadBytes==count*4&&usage.readbackBytes==(verify?uint64_t(frames+warmup)*edge*edge*4:0),
               "Unexpected palette or image traffic");
        std::ofstream csv(out/"samples.csv");
        csv.precision(10);
        csv<<"index,frame_ms,prepare_ms,record_ms,submit_ms,wait_ms,gpu_ms\n";
        for(const auto& r:rows)
            csv<<r.index<<','<<r.frame<<','<<r.prepare<<','<<r.record<<','<<r.submit<<','<<r.wait<<','<<r.gpu<<'\n';
        ensure(csv.good(),"Failed to save samples");
        std::cout<<"work mode="<<mode<<" pass="<<pass<<" cells="<<width*width<<" pixels="<<edge*edge
                 <<" materials="<<count<<" indexing="<<d.sampledImageIndexing<<" mesh="<<features.mesh
                 <<" upload="<<usage.uploadBytes<<" readback="<<usage.readbackBytes
                 <<" peak="<<usage.peakBytes<<" views="<<usage.views<<" warmup="<<warmup<<" frames="<<frames<<'\n';
    }
};
}
int main(int argc,char** argv)try{
    using namespace geo;
    ensure(argc==7,"Expected mode, pass, output directory, grid width, warmup, frames");
    const Mode mode=argv[1],pass=argv[2];
    const auto width=std::stoul(argv[4]),warmup=std::stoul(argv[5]),frames=std::stoul(argv[6]);
    ensure((width==8||width==64)&&warmup<=65536&&frames&&frames<=65536,"Invalid geometry workload");
    ensure(pass=="verify"||pass=="api"||pass=="ticks"||pass=="time","Invalid geometry pass");
    Device d;
    Features features(mode);
    const bool available=features.init(d,pass=="verify")&&(pass!="ticks"||d.timestampBits);
    if(available){
        Draw experiment(d,features,pass=="ticks");
        experiment.run(mode,pass,argv[3],width,warmup,frames);
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Geometry validation diagnostics");
    return available?0:77;
}catch(const std::exception& e){
    std::cerr<<"Geometry: "<<e.what()<<'\n';
    return 1;
}
