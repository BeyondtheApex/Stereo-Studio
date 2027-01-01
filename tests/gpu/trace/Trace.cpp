#include "../TestFrame.hpp"
#include "../TestShader.hpp"
#include "gpu/graph/RayScene.hpp"
#include "gpu/trace/Pipeline.hpp"
#include <array>
#include <bit>
#include <cstring>
#include <iostream>

namespace {
using namespace studio;
using namespace studio::gpu;
using Row=std::array<uint32_t,4>;
using Hits=std::array<Row,4>;
constexpr auto raygen=VK_SHADER_STAGE_RAYGEN_BIT_KHR;
constexpr auto miss=VK_SHADER_STAGE_MISS_BIT_KHR;
constexpr auto hit=VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
constexpr auto acceleration=VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
constexpr auto storage=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
constexpr TracePipeline::Extent size{4,1,1};
struct Program {
    Device& device;
    VkDescriptorSetLayout descriptors{};
    VkPipelineLayout layout{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    std::array<VkPipelineShaderStageCreateInfo,3> stages{};
    std::unique_ptr<TracePipeline> pipeline;
    void create(const std::filesystem::path& folder){
        const auto dev=device.dev;
        const std::array<VkDescriptorSetLayoutBinding,2> ports{{{0,acceleration,1,raygen},{1,storage,1,raygen}}};
        VkDescriptorSetLayoutCreateInfo table{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        table.bindingCount=2;table.pBindings=ports.data();
        STUDIO_VK(vkCreateDescriptorSetLayout(dev,&table,nullptr,&descriptors));
        VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        info.setLayoutCount=1;info.pSetLayouts=&descriptors;
        STUDIO_VK(vkCreatePipelineLayout(dev,&info,nullptr,&layout));
        const std::array<VkDescriptorPoolSize,2> counts{{{acceleration,1},{storage,1}}};
        VkDescriptorPoolCreateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        allocation.poolSizeCount=2;allocation.pPoolSizes=counts.data();allocation.maxSets=1;
        STUDIO_VK(vkCreateDescriptorPool(dev,&allocation,nullptr,&pool));
        VkDescriptorSetAllocateInfo bind{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        bind.descriptorPool=pool;bind.descriptorSetCount=1;bind.pSetLayouts=&descriptors;
        STUDIO_VK(vkAllocateDescriptorSets(dev,&bind,&set));
        const std::array kinds{raygen,miss,hit};
        const std::array names{"launch","missRay","hitRay"};
        for(size_t i=0;i<3;++i){
            auto& stage=stages[i];
            stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            stage.stage=kinds[i];stage.pName=names[i];
            stage.module=studio::gpu::test::fixtureShader(device,folder/(std::string(names[i])+".spv"));
        }
        test::rejects([&]{TracePipeline invalid(device,layout,stages,0);},"Invalid recursion accepted");
        auto bad=stages;
        std::swap(bad[1],bad[2]);
        test::rejects([&]{TracePipeline invalid(device,layout,bad);},"Invalid SBT group order");
        pipeline=std::make_unique<TracePipeline>(device,layout,stages);
        test::rejects([&]{pipeline->validate({0,1,1});},"Empty trace accepted");
        test::rejects([&]{pipeline->validate({65536,65536,65536});},"Oversized trace accepted");
        pipeline->validate(size);
    }
    void update(VkAccelerationStructureKHR scene,BufferView dst)const{
        VkWriteDescriptorSetAccelerationStructureKHR hierarchy{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        hierarchy.accelerationStructureCount=1;hierarchy.pAccelerationStructures=&scene;
        VkDescriptorBufferInfo buffer{dst.handle,dst.offset,dst.bytes};
        VkWriteDescriptorSet writes[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,&hierarchy,set,0,0,1,acceleration},
                                      {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,1,0,1,storage,nullptr,&buffer}};
        vkUpdateDescriptorSets(device.dev,2,writes,0,nullptr);
    }
    ~Program(){
        pipeline.reset();
        for(auto& stage:stages)if(stage.module)vkDestroyShaderModule(device.dev,stage.module,nullptr);
        if(pool)vkDestroyDescriptorPool(device.dev,pool,nullptr);
        if(layout)vkDestroyPipelineLayout(device.dev,layout,nullptr);
        if(descriptors)vkDestroyDescriptorSetLayout(device.dev,descriptors,nullptr);
    }
};
void run(Device& device,const std::filesystem::path& folder){
    Program program{device};
    program.create(folder);
    Resources pool(device,1);
    test::Frame frame(device);
    auto& graph=frame.graph;
    std::array<VkAccelerationStructureInstanceKHR,2> instances{};
    for(uint32_t i=0;i<2;++i){
        auto& t=instances[i];
        for(uint32_t j=0;j<3;++j)t.transform.matrix[j][j]=1;
        t.transform.matrix[0][3]=i*4.f;
        t.instanceCustomIndex=i?91:17;
        t.mask=1u<<i;
    }
    RayScene scene(device,pool,3,12,instances);
    const auto deform=RayGeometry::Deforming;
    const std::array meshes{RayMesh{3,12,3},RayMesh{3,12}};
    const std::array mapping{0u,1u};
    test::rejects([&]{RayScene bad(device,pool,meshes,instances,std::array{0u,2u},deform);},"Wrong mesh");
    test::rejects([&]{RayScene bad(device,pool,meshes,instances,mapping,deform,{1});},"Storage budget");
    RayScene indexed(device,pool,meshes,instances,mapping,deform);
    const auto topology=pool.buffer(24,bufferUsage(Use::BuildInput)|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const std::array positions{-1.f,-1.f,3.f,1.f,-1.f,3.f,0.f,1.f,3.f};
    const auto stream=pool.buffer(sizeof(positions),bufferUsage(Use::BuildInput)|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const auto output=pool.buffer(sizeof(Hits),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const auto command=pool.buffer(16,bufferUsage(Use::TraceIndirect)|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const auto& pipeline=*program.pipeline;
    for(uint32_t iteration=0;iteration<2;++iteration){
        if(iteration&&!device.raySupport->indirect)break;
        graph.reset();pool.begin(graph,0);
        Id root;
        if(!iteration){
            const auto geometry=pool.bind(stream);
            pool.upload(geometry,std::as_bytes(std::span(positions)));
            root=scene.build(graph,{geometry,Use::BuildInput});
        }else root=scene.read(graph,pool);
        const Binding world{root,Use::TraceAS},destination{pool.bind(output),Use::StorageWrite};
        program.update(pool.query(world),graph.resolve(destination));
        std::vector<Binding> inputs{pipeline.table(graph,pool),world,destination};
        VkDeviceAddress indirect{};
        if(iteration){
            const auto args=pool.bind(command);
            pool.upload(args,std::as_bytes(std::span(size)),4);
            test::rejects([&]{pipeline.address(graph,{args,Use::TraceIndirect});},"Long trace indirect buffer");
            inputs.push_back({args,Use::TraceIndirect,4,12});
            indirect=pipeline.address(graph,inputs.back());
        }
        graph.task("Trace triangles",Kind::Trace,inputs,[&,indirect](VkCommandBuffer cmd){
            constexpr auto bind=VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR;
            vkCmdBindPipeline(cmd,bind,pipeline.handle());
            vkCmdBindDescriptorSets(cmd,bind,program.layout,0,1,&program.set,0,nullptr);
            pipeline.trace(cmd,size,indirect);
        });
        const auto ticket=pool.readback(destination.resource);
        frame.submit(pool);
        frame.finish(pool,0);
        const auto bytes=pool.read(ticket);
        Hits actual{};
        ensure(bytes.size()==sizeof(actual),"Ray result size");
        std::memcpy(&actual,bytes.data(),bytes.size());
        const auto z=std::bit_cast<uint32_t>(3.f);
        const Row absent{~0u,~0u,~0u,~0u};
        ensure(actual==Hits{{Row{17,0,z,0},absent,absent,Row{91,0,z,1}}},"SBT result mismatch");
    }
    graph.reset();pool.begin(graph,0);
    auto streams=[&]{
        Binding v{pool.bind(stream),Use::BuildInput};
        return std::array{RayStreams{v,Binding{pool.bind(topology),Use::BuildInput,0,12}},RayStreams{v,{}}};
    };
    auto input=streams();
    const std::array indices{0u,1u,2u,1u,2u,0u};
    pool.upload(input[0].positions.resource,std::as_bytes(std::span(positions)));
    pool.upload(input[0].indices->resource,std::as_bytes(std::span(indices)));
    test::rejects([&]{indexed.build(graph,std::span(input).first(1));},"Short BLAS list");
    indexed.build(graph,input);
    frame.submit(pool);frame.finish(pool,0);
    graph.reset();pool.begin(graph,0);
    input=streams();
    input[0].indices->offset=12;
    test::rejects([&]{indexed.update(graph,input);},"Refit changed topology");
    input[0].indices.reset();
    test::rejects([&]{indexed.update(graph,input);},"Missing topology");
    pool.cancel();
    ensure(indexed.view().publication().version==1,"Failed refit published a version");
    std::cout<<"rays=4 sbt_bytes="<<pipeline.tableBytes()<<" direct=1 indirect="<<bool(device.raySupport->indirect)
             <<" queries="<<device.raySupport->queries<<" version="<<scene.publication().version<<'\n';
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==3,"Expected program directory and mode");
    std::string_view mode=argv[2];
    studio::DeviceBootstrap boot;
    boot.rayTracing=mode!="off";
    const bool queries=mode!="tracing";
    studio::Device d;
    d.init(boot,true,UINT32_MAX,14,queries);
    const auto queue=d.graphQueue();
    studio::ensure((queries||!queue.rayQuery)&&(boot.rayTracing||!queue.rayTracingPipeline),"Unexpected ray feature");
    if(queue.rayTracingPipeline)run(d,argv[1]);
    else studio::gpu::test::rejects([&]{studio::gpu::TracePipeline unsupported(d,{},{});},"Tracing bypassed device feature");
    d.destroy();
    studio::ensure(!d.validationErrors&&!d.validationWarnings,"Ray trace validation diagnostics");
    return boot.rayTracing&&(!queue.rayTracingPipeline||(queries&&!queue.rayQuery))?77:0;
}catch(const std::exception& error){
    std::cerr<<error.what()<<'\n';
    return 1;
}
