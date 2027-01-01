#pragma once
#include "renderer/Plan.hpp"
#include "gpu/Device.hpp"
#include "gpu/graph/Commands.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>

namespace bench {
using namespace studio;
using namespace studio::render;
using json=nlohmann::json;
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
inline double ms(Clock::time_point t){return std::chrono::duration<double,std::milli>(Clock::now()-t).count();}
inline json read(const fs::path& p){
    std::ifstream f(p,std::ios::binary);
    ensure(bool(f),"Cannot open "+p.string());
    return json::parse(f);
}
inline void readInto(const fs::path& path,void* dst,size_t n,size_t offset=0){
    std::ifstream f(path,std::ios::binary|std::ios::ate);
    ensure(f&&size_t(f.tellg())==n+offset,"Unexpected length for "+path.string());
    f.seekg(offset);
    ensure(bool(f.read(static_cast<char*>(dst),n)),"Short read "+path.string());
}
inline Input bufferInput(Device& d,uint32_t port,const std::shared_ptr<Buffer>& b,uint64_t version=1,bool host=false){
    gpu::Access writes=host?gpu::Access{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT}:
        gpu::Access{VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT};
    gpu::BufferView view{b->handle,0,b->bytes,b->usage,{},b->identity};
    return {port,view,{d.graphQueue(),writes,version,b->identity,1,host?gpu::TimelinePoint{}:d.submittedPoint()},
        b,{},wire::RenderSemantic::Data,Select::Submitted};
}

struct Assets {
    Device& d;
    const Plan& plan;
    std::vector<Input> inputs;
    std::vector<AccelerationInput> acceleration;
    std::vector<std::pair<size_t,uint32_t>> history;
    std::map<std::string,size_t> buffers;
    gpu::Resources pool;
    std::unique_ptr<gpu::RayScene> scene;
    uint64_t uploaded{},textureBytes{},asBytes{},asBuildBytes{},scratch{};
    double asMs{},compactMs{},uploadMs{};
    explicit Assets(Device& device,const Plan& graph):d(device),plan(graph),pool(device,1){}
    const auto& resource(uint32_t port)const{return plan.description().resources.at(port);}
    void loadBuffer(const fs::path& dir,const json& file,const json& data){
        auto name=file.at("name").get<std::string>();
        // A diagnostic plan can declare a strict subset of the scene cache.
        // The executor will still reject any missing live port.
        if(std::ranges::none_of(plan.description().resources,[&](auto& r){return r.external&&r.name==name;}))return;
        auto id=plan.findInput(name);
        if(!id)return;
        size_t bytes=resource(*id).width;
        ensure(bytes==file.at("bytes").get<size_t>(),"Buffer size mismatch "+name);
        auto usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if(name=="indices")usage|=VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        if((name=="vertices"||name=="indices")&&!plan.accelerationInputs().empty())
            usage|=gpu::bufferUsage(gpu::Use::BuildInput);
        auto b=std::make_shared<Buffer>(d.buffer(bytes,usage));
        if(plan.diagnostics().labels)d.debugName(*b,resource(*id).name.c_str());
        auto stage=d.staging(bytes);
        if(name=="indices"){
            // A sequential-write staging allocation can be write-combined.
            // Do not walk millions of indices by reading back that mapping.
            std::vector<uint32_t> words(bytes/4);
            ensure(bytes%4==0,"Invalid index buffer length");
            readInto(dir/(name+".bin"),words.data(),bytes);
            for(auto& m:data.at("meshes")){
                size_t first=m.at("first"),n=m.at("count"),limit=m.at("vertices");
                ensure(first<=bytes/4&&n<=bytes/4-first&&n%3==0,"Invalid index range");
                for(size_t i=first;i<first+n;i++)ensure(words[i]<limit,"Invalid BLAS index");
            }
            std::memcpy(stage.mapped,words.data(),bytes);
        }else readInto(dir/(name+".bin"),stage.mapped,bytes);
        STUDIO_VK(vmaFlushAllocation(stage.allocator,stage.allocation,0,bytes));
        d.immediate([&](VkCommandBuffer cmd){
            VkBufferCopy region{0,0,bytes};
            vkCmdCopyBuffer(cmd,stage.handle,b->handle,1,&region);
        },stage,*b);
        buffers.emplace(name,inputs.size());
        inputs.push_back(bufferInput(d,*id,b));
        uploaded+=bytes;
    }
    void textures(const fs::path& dir,const fs::path& source,const json& data){
        struct Copy {
            uint32_t port;
            std::shared_ptr<Image> image;
            std::vector<VkBufferImageCopy> levels;
        };
        std::vector<Copy> batch;
        size_t at=0;
        auto stage=d.staging(64ull<<20);
        auto flush=[&]{
            if(batch.empty())return;
            if(at)STUDIO_VK(vmaFlushAllocation(stage.allocator,stage.allocation,0,at));
            d.immediate([&](VkCommandBuffer cmd){
                for(auto& copy:batch){
                    auto& image=*copy.image;
                    image.to(cmd,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                    if(!copy.levels.empty())
                        vkCmdCopyBufferToImage(cmd,stage.handle,image.handle,image.layout,
                            uint32_t(copy.levels.size()),copy.levels.data());
                    else{
                        const VkImageSubresourceRange full{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
                        constexpr VkClearColorValue black{};
                        vkCmdClearColorImage(cmd,image.handle,image.layout,&black,1,&full);
                    }
                    image.to(cmd,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                }
            },stage,batch);
            for(auto& copy:batch){
                auto& im=*copy.image;
                const auto& r=resource(copy.port);
                Input v{copy.port,{},{d.graphQueue(),{},1,1000ull+copy.port,1,d.submittedPoint()},copy.image};
                v.sample={im.handle,im.view,VK_IMAGE_VIEW_TYPE_2D,im.format,im.extent,VK_IMAGE_ASPECT_COLOR_BIT,1,1,im.mips};
                v.semantic=r.semantic;v.select=Select::Submitted;
                if(r.name.starts_with("prev_"))history.emplace_back(inputs.size(),plan.output(r.name.substr(5)));
                inputs.push_back(std::move(v));
            }
            batch.clear();at=0;
        };
        for(const auto& r:plan.description().resources){
            if(!r.external||r.format==wire::RenderFormat::Buffer)continue;
            auto port=plan.findInput(r.name);
            if(!port)continue;
            const bool dds=r.name.starts_with("tex_"),empty=r.name.starts_with("prev_");
            const auto fmt=formatOf(r.format);
            ensure(r.layers==1&&r.samples==1,"Static inputs must be single 2D views");
            auto im=std::make_shared<Image>(d.image({r.width,r.height},fmt,
                VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,1,r.mips));
            if(plan.diagnostics().labels)d.debugName(*im,r.name.c_str());
            Copy copy{*port,im};
            if(!empty){
                size_t bytes=0;
                for(uint32_t i=0;i<r.mips;i++){
                    uint32_t w=std::max(1u,r.width>>i),h=std::max(1u,r.height>>i);
                    VkBufferImageCopy level{};
                    level.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,i,0,1};
                    level.imageExtent={w,h,1};level.bufferOffset=bytes;
                    copy.levels.push_back(level);
                    bytes+=dds?size_t((w+3)/4)*((h+3)/4)*16:size_t(w)*h*8;
                }
                ensure(bytes<=stage.bytes,"Texture exceeds staging capacity");
                if(at+bytes>stage.bytes)flush();
                fs::path file=dir/(r.name+".bin");
                if(dds){
                    auto& t=data.at("textures").at(std::stoul(r.name.substr(4)));
                    file=source/t.at("uri").get<std::string>();
                    ensure(t.at("bytes").get<size_t>()==bytes,"Compressed texture shape mismatch");
                }else ensure(fmt==VK_FORMAT_R16G16B16A16_SFLOAT,"Expected RGBA16F data texture");
                readInto(file,static_cast<std::byte*>(stage.mapped)+at,bytes,dds?148:0);
                for(auto& level:copy.levels)level.bufferOffset+=at;
                at=(at+bytes+15)&~size_t(15);
                textureBytes+=bytes;
            }
            batch.push_back(std::move(copy));
        }
        flush();
        uploaded+=textureBytes;
    }
    void build(const json& data,bool compact){
        if(plan.accelerationInputs().empty())return;
        auto start=Clock::now();
        gpu::Commands commands(d,d.graphQueue(),1);
        std::vector<gpu::RayMesh> meshes;
        std::vector<gpu::RayStreams> streams;
        for(auto& m:data.at("meshes")){
            uint32_t count=m.at("vertices"),ix=m.at("count"),mode=m.at("mode");
            uint64_t vertex=m.at("vertex"),first=m.at("first");
            ensure(vertex+count<=inputs.at(buffers.at("vertices")).view.bytes/48,"Bad vertex range");
            meshes.push_back({count,48,ix,mode!=1});
            streams.push_back({{{},gpu::Use::BuildInput,vertex*48,count*48ull},
                gpu::Binding{{},gpu::Use::BuildInput,first*4,ix*4ull}});
        }
        std::vector<VkAccelerationStructureInstanceKHR> instances;
        std::vector<uint32_t> mapping;
        uint32_t index=0;
        for(auto& entry:data.at("instances")){
            const uint32_t mesh=entry.at("mesh");
            ensure(mesh<meshes.size(),"Missing BLAS");
            VkAccelerationStructureInstanceKHR i{};
            const auto m=entry.at("transform").get<std::array<float,12>>();
            std::memcpy(i.transform.matrix,m.data(),sizeof(i.transform.matrix));
            i.mask=entry.at("rayMask").get<uint8_t>();
            i.instanceCustomIndex=index++;
            i.flags=VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            instances.push_back(i);mapping.push_back(mesh);
        }
        const auto mode=compact?gpu::RayGeometry::Compactable:gpu::RayGeometry::Fixed;
        scene=std::make_unique<gpu::RayScene>(d,pool,meshes,instances,mapping,mode);
        ensure(commands.begin(0),"Cannot start AS builder");
        auto& graph=commands.graph();
        pool.begin(graph,0);
        auto stream=[&](const char* name){
            auto& b=inputs.at(buffers.at(name));
            return pool.external(b.view,b.producer,b.lease,name);
        };
        auto vertices=stream("vertices"),indices=stream("indices");
        for(auto& pair:streams){
            pair.positions.resource=vertices;
            pair.indices->resource=indices;
        }
        scene->build(graph,streams);
        auto finish=[&](const char* name){
            auto point=commands.commit(name);
            pool.submitted(point);
            STUDIO_VK(d.wait(point,UINT64_MAX));
            ensure(pool.retire(0)&&commands.retire(0),"AS builder not retired");
        };
        finish("static hierarchy");
        asBuildBytes=scene->storageBytes();
        if(compact){
            const auto packing=Clock::now();
            ensure(commands.begin(0),"Cannot start AS compaction");
            pool.begin(graph,0);
            if(auto smaller=scene->compact(graph)){
                finish("compact static hierarchy");
                scene=std::move(smaller);
            }else{
                pool.cancel();
                commands.cancel();
            }
            compactMs=ms(packing);
        }
        acceleration.push_back({plan.accelerationInput("world"),scene->view()});
        asBytes=scene->storageBytes();scratch=scene->scratchBytes();asMs=ms(start);
    }
    void load(const fs::path& dir,const fs::path& source,bool compact){
        auto start=Clock::now();
        auto data=read(dir/"scene.json");
        ensure(data.at("version")==1,"Unknown scene cache format");
        for(auto& file:data.at("files"))loadBuffer(dir,file,data);
        textures(dir,source,data);
        uploadMs=ms(start);
        build(data,compact);
    }
};
}
