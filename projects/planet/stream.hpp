#pragma once
#include "flight.hpp"
#include "gpu/Device.hpp"
#include "gpu/graph/Commands.hpp"
#include "renderer/TextureStream.hpp"
#include <filesystem>
#include <fstream>
#include <future>
#include <map>

namespace pelagos {
using namespace studio;
using namespace studio::render;
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
inline double ms(Clock::time_point start){return std::chrono::duration<double,std::milli>(Clock::now()-start).count();}
inline json readJson(const fs::path& file){
    std::ifstream in(file,std::ios::binary);
    ensure(bool(in),"Missing "+file.string());
    return json::parse(in);
}
using Bytes=std::vector<std::byte>;
inline void append(Bytes& dst,const fs::path& file,size_t length){
    std::ifstream f(file,std::ios::ate|std::ios::binary);
    ensure(f&&f.tellg()==std::streamoff(length),"Wrong file size: "+file.string());
    const auto offset=dst.size();
    dst.resize(offset+length);
    f.seekg(0);
    ensure(bool(f.read(reinterpret_cast<char*>(dst.data()+offset),length)),"Short read: "+file.string());
}
inline Input hostInput(Device& d,uint32_t port,const std::shared_ptr<Buffer>& b,uint64_t version){
    gpu::BufferView view{b->handle,0,b->bytes,b->usage,{},b->identity};
    const gpu::Access write{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT};
    return {port,view,{d.graphQueue(),write,version,b->identity,1,{}},b,{},wire::RenderSemantic::Data,Select::Submitted};
}
struct Part {float transform[12];float attr[4];uint32_t mesh,vertex,first,count;};
static_assert(sizeof(Part)==80);
struct Chunk {
    Bytes shape,paint,parts;
    double readMs{};
    uint64_t bytes()const{return shape.size()+paint.size()+parts.size();}
};

struct Stream {
    // Each generation owns its publication until all renderer receipts release
    // it. One non-blocking upload graph may be pending ahead of the trajectory.
    struct Generation {
        int level{};
        uint32_t count{};
        std::unique_ptr<TextureStream> texture;
        std::unique_ptr<gpu::Resources> buildPool;
        std::unique_ptr<gpu::RayScene> hierarchy;
        Input image{},parts{};
        gpu::TimelinePoint point{};
        uint64_t bytes{};
        bool busy()const{
            return (hierarchy&&(hierarchy->busy()||parts.lease.use_count()>1))||
                   (image.lease&&image.lease.use_count()>1);
        }
    };
    Device& device;
    const Plan& plan;
    const fs::path root;
    const json scene;
    const bool restricted,hot;
    gpu::Commands uploader;
    std::vector<Input> inputs;
    size_t shapeIndex{},paintIndex{},partsIndex{};
    std::vector<AccelerationInput> world;
    std::unique_ptr<TextureStream> weather;
    std::unique_ptr<Generation> shape,rig,pending;
    std::vector<std::unique_ptr<Generation>> retiring;
    std::vector<gpu::RayMesh> meshes;
    std::vector<gpu::RayStreams> streams;
    std::array<Chunk,4> cache;
    std::future<Chunk> reader;
    Bytes cumulative;
    uint64_t uploaded{},peak{},baseBytes{},budget{};
    uint32_t frameIndex{},fallbackFrames{};
    double seconds{};
    int next=0;
    bool visible=false;
    json log=json::array();
    Stream(Device& d,const Plan& p,const fs::path& folder,const json& config):
        device(d),plan(p),root(folder),scene(readJson(root/"scene.json")),
        restricted(config.value("restricted",false)),hot(config.value("hot",false)),
        uploader(d,d.graphQueue(),1),budget(config.value("budgetMiB",128ull)<<20){
        ensure(scene.at("version")==1&&scene.at("pages").size()==3,"Unexpected station manifest");
        ensure(scene.at("count").get<size_t>()*sizeof(Part)==resource("parts").width,"Plan and assets disagree");
        for(const auto& name:{"vertices","indices","channel","lamps"}){
            const bool index=name==std::string_view("indices");
            const auto& desc=resource(name);
            Bytes data;
            append(data,root/(std::string(name)+".bin"),desc.width);
            auto usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|gpu::bufferUsage(gpu::Use::BuildInput);
            if(index)usage|=VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
            auto b=std::make_shared<Buffer>(d.buffer(data.size(),usage,true));
            b->write(data.data(),data.size());
            inputs.push_back(hostInput(d,p.input(name),b,1));
            baseBytes+=data.size();uploaded+=data.size();
            if(index)validateMeshes(data);
        }
        auto map=textureData("weather",0);
        weather=std::make_unique<TextureStream>(d,p,"weather",1,budget);
        baseBytes+=weather->required();
        ensure(uploader.begin(0)&&weather->record(uploader.graph(),1,map),"Weather upload unavailable");
        const auto done=uploader.commit("synoptic field");
        inputs.push_back(weather->publish(done));
        uploaded+=map.size();
        STUDIO_VK(d.wait(done,UINT64_MAX));
        ensure(uploader.retire(0),"Weather submission busy");
        shapeIndex=inputs.size();inputs.emplace_back();
        paintIndex=inputs.size();inputs.emplace_back();
        partsIndex=inputs.size();inputs.emplace_back();
    }
    const wire::RenderResource& resource(const std::string& name)const{
        return plan.description().resources.at(plan.input(name));
    }
    void validateMeshes(const Bytes& data){
        for(const auto& m:scene.at("meshes")){
            uint32_t n=m.at("vertices"),v=m.at("vertex"),i=m.at("first"),count=m.at("count");
            ensure(n&&count&&!(count%3)&&uint64_t(i)+count<=data.size()/4&&
                   uint64_t(v)+n<=resource("vertices").width/32,"Invalid mesh bounds");
            for(uint32_t k=0;k<count;k++){
                uint32_t word;
                std::memcpy(&word,data.data()+size_t(i+k)*4,4);
                ensure(word<n,"Invalid primitive index");
            }
            meshes.push_back({n,32,count,true});
            streams.push_back({{{},gpu::Use::BuildInput,v*32ull,n*32ull},gpu::Binding{{},gpu::Use::BuildInput,i*4ull,count*4ull}});
        }
    }
    Bytes textureData(const std::string& name,uint32_t first)const{
        const auto& r=resource(name);
        Bytes data;
        data.reserve(TextureStream::layout(plan,name,first).bytes);
        for(uint32_t m=first;m<r.mips;m++){
            const size_t bytes=size_t(std::max(1u,r.width>>m))*std::max(1u,r.height>>m)*
                               std::max(1u,r.depth.value_or(1u)>>m)*4;
            append(data,root/(name+"-"+std::to_string(m)+".bin"),bytes);
        }
        return data;
    }
    // Level 1 upgrades the volume. Levels 0, 2 and 3 publish coherent
    // geometry, acceleration structure and matching surface mip suffixes.
    static uint32_t paintMip(int level){return level==0?4:level==2?2:0;}
    Chunk load(int level)const{
        const auto start=Clock::now();
        Chunk c;
        if(level<2)c.shape=textureData("shape",1-level);
        if(level!=1){
            const auto j=level?level-1:0;
            c.paint=textureData("paint",paintMip(level));
            const size_t count=scene.at("pages").at(j).at("parts");
            append(c.parts,root/("parts"+std::to_string(j)+".bin"),count*sizeof(Part));
        }
        c.readMs=ms(start);
        return c;
    }
    void event(const char* what,int level,uint64_t bytes=0,double cost=0.){
        log.push_back({{"frame",frameIndex},{"t",seconds},{"level",level},{"event",what},{"bytes",bytes},{"ms",cost}});
    }
    void recordRig(Generation& gen,const Chunk& c,gpu::Graph& graph){
        const size_t capacity=resource("parts").width;
        ensure(cumulative.size()+c.parts.size()<=capacity,"Station buffer overrun");
        cumulative.insert(cumulative.end(),c.parts.begin(),c.parts.end());
        gen.count=uint32_t(cumulative.size()/sizeof(Part));
        ensure(gen.count==scene.at("pages").at(gen.level?gen.level-1:0).at("count"),"Torn geometry page");
        auto b=std::make_shared<Buffer>(device.buffer(capacity,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,true));
        b->write(cumulative.data(),cumulative.size());
        gen.parts=hostInput(device,plan.input("parts"),b,gen.level+1);
        gen.bytes+=capacity;
        uploaded+=cumulative.size();
        if(plan.accelerationInputs().empty())return;
        std::vector<VkAccelerationStructureInstanceKHR> instances(gen.count);
        std::vector<uint32_t> mapping(gen.count);
        for(uint32_t j=0;j<gen.count;j++){
            Part p;
            std::memcpy(&p,cumulative.data()+size_t(j)*sizeof(Part),sizeof(Part));
            auto& instance=instances[j];
            auto& mesh=scene.at("meshes").at(p.mesh);
            ensure(mesh.at("vertex")==p.vertex&&mesh.at("first")==p.first&&mesh.at("count")==p.count,
                   "Raster/ray geometry mismatch");
            std::memcpy(instance.transform.matrix,p.transform,sizeof(p.transform));
            instance.mask=1;
            instance.instanceCustomIndex=j;
            instance.flags=VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            mapping[j]=p.mesh;
        }
        gen.buildPool=std::make_unique<gpu::Resources>(device,1);
        auto& pool=*gen.buildPool;
        gen.hierarchy=std::make_unique<gpu::RayScene>(device,pool,meshes,instances,mapping);
        pool.begin(graph,0);
        gen.bytes+=gen.hierarchy->storageBytes()+gen.hierarchy->scratchBytes();
        const auto vertices=pool.external(inputs[0].view,inputs[0].producer,inputs[0].lease,"primitives");
        const auto indices=pool.external(inputs[1].view,inputs[1].producer,inputs[1].lease,"indices");
        for(auto& s:streams){s.positions.resource=vertices;s.indices->resource=indices;}
        gen.hierarchy->build(graph,streams);
    }
    void account(){
        uint64_t total=baseBytes;
        for(auto p:{shape.get(),rig.get(),pending.get()})if(p)total+=p->bytes;
        for(auto& g:retiring)total+=g->bytes;
        peak=std::max(total,peak);
        ensure(total<=budget,"Scene stream exceeds configured device budget");
    }
    void upload(const Chunk& c){
        event("read",next,c.bytes(),c.readMs);
        const auto start=Clock::now();
        ensure(!pending&&uploader.begin(0),"Overlapping stream uploads");
        auto& graph=uploader.graph();
        pending=std::make_unique<Generation>();
        auto& gen=*pending;
        gen.level=next;
        auto record=[&](const char* name,uint32_t mip,const Bytes& data,Generation& dest){
            dest.texture=std::make_unique<TextureStream>(device,plan,name,1,budget);
            dest.bytes+=dest.texture->required(mip);
            ensure(dest.texture->record(graph,next+1,data,mip),"Texture slot unavailable");
            uploaded+=data.size();
        };
        if(next==0){
            shape=std::make_unique<Generation>();
            record("shape",1,c.shape,*shape);
        }
        if(next==1)record("shape",0,c.shape,gen);
        else{
            record("paint",paintMip(next),c.paint,gen);
            recordRig(gen,c,graph);
        }
        account();
        gen.point=uploader.commit("atmosphere / installation streaming");
        if(gen.buildPool)gen.buildPool->submitted(gen.point);
        // Give publications their own lease counter. The texture pool also
        // owns its internal ticket, so counting that ticket would pin every
        // superseded mip tail for the entire flight.
        auto publish=[&](Generation& g){
            g.image=g.texture->publish(gen.point);
            g.image.lease=std::make_shared<std::shared_ptr<const void>>(g.image.lease);
        };
        publish(gen);
        if(!next)publish(*shape);
        event("upload",next,gen.bytes,ms(start));
    }
    bool activate(bool startup){
        const auto result=device.wait(pending->point,startup?UINT64_MAX:0);
        if(result==VK_TIMEOUT)return false;
        STUDIO_VK(result);
        ensure((!pending->buildPool||pending->buildPool->retire(0))&&uploader.retire(0),"Producer not retired");
        event("ready",next);
        if(next==1){
            retiring.push_back(std::move(shape));
            shape=std::move(pending);
        }else{
            if(rig)retiring.push_back(std::move(rig));
            rig=std::move(pending);
            world.clear();
            if(rig->hierarchy)world.push_back({plan.accelerationInput("station"),rig->hierarchy->view()});
            inputs[partsIndex]=rig->parts;
            inputs[paintIndex]=rig->image;
        }
        inputs[shapeIndex]=shape->image;
        event("switch",next++);
        return true;
    }
    void release(){
        std::erase_if(retiring,[&](auto& g){
            if(g->busy())return false;
            event("retire",g->level,g->bytes);
            return true;
        });
    }
    static int needed(const Pose& p){
        if(p.range<2800.)return 3;
        if(p.range<15400.)return 2;
        if(p.altitude<176000.)return 1;
        return 0;
    }
    void start(const Pose& p){
        seconds=p.t;
        if(hot)for(int j=0;j<4;j++)cache[j]=load(j);
        while(next<=needed(p)){
            event("request",next);
            if(hot)upload(cache[next]);else upload(load(next));
            activate(true);
            release();
        }
    }
    void update(uint32_t frame,const Pose& p,const Pose& ahead,Frame& f,bool isolated=false){
        frameIndex=frame;seconds=p.t;
        if(!retiring.empty())release();
        if(isolated){
            while(next<=needed(p)){
                event("request",next);
                if(hot)upload(cache[next]);else upload(load(next));
                activate(true);
            }
        }
        if(pending)activate(false);
        const auto demand=needed(p);
        if(!isolated&&!pending&&next<=std::max(demand,restricted?demand:needed(ahead))){
            if(hot){event("request",next);upload(cache[next]);}
            else if(!reader.valid()){
                event("request",next);
                reader=std::async(std::launch::async,[this,level=next]{return load(level);});
            }else if(reader.wait_for(std::chrono::seconds(0))==std::future_status::ready)upload(reader.get());
        }
        if(demand>=next)++fallbackFrames;
        if(!visible&&p.range<24500.){event("in-range",rig->level);visible=true;}
        f[3].z=float(rig->count);
        f[25]={shape->image.sample.firstMip,rig->image.sample.firstMip,rig->level,0};
    }
};
}

