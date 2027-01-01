#pragma once
#include "renderer/Command.hpp"
#include "../gpu/TestFrame.hpp"
#include <cstring>

namespace embedded {
using namespace studio;
using namespace studio::render;
using namespace studio::gpu;
using bridge::SceneShaders;

template<class F> void reject(F f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Invalid embedded recording accepted");
}
inline void recording(Device& device,const SceneShaders& lib,const std::filesystem::path& folder){
    PipelineCache cache(device);
    const auto& doc=lib.document();
    auto direct=Plan::load(folder/"Stream.ir.json");
    auto transform=Plan::load(folder/"Compute.ir.json");
    // The standalone and embedded variants must share both physical pipelines.
    {
        Executor raster(cache,direct,1),numbers(cache,transform,1);
    }
    RasterState raster;
    raster.stream=lib.stream("streamVertex",{});
    raster.color=VK_FORMAT_R8G8B8A8_UNORM;
    auto make=[&](const RasterState& state){
        return Kernel::graphics(cache,doc,lib.shader("streamVertex"),lib.shader("streamPixel"),state);
    };
    auto graphics=make(raster);
    auto compute=Kernel::compute(cache,doc,lib.shader("apply"));
    ensure(cache.size()==2&&graphics->streamStride()==32&&compute->localSize()[0]==16&&
           compute->constantBytes()==8,"Embedded pipeline diverged");
    reject([&]{auto bad=raster;bad.stream.reset();make(bad);});
    reject([&]{auto bad=raster;bad.color=VK_FORMAT_R32_UINT;make(bad);});
    reject([&]{auto bad=raster;bad.stream->stride=8;make(bad);});
    reject([&]{auto bad=lib.shader("apply");bad.args[0].access=wire::RenderAccess::Write;
                Kernel::compute(cache,doc,std::move(bad));});
    reject([&]{Kernel::compute(cache,doc,lib.shader("streamPixel"));});
    Resources pool(device,1);
    const auto first=pool.buffer(76,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const auto a=pool.buffer(76,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const auto b=pool.buffer(76,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const auto v=pool.buffer(128,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const auto ix=pool.buffer(12,VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const auto c=pool.image({8,4},raster.color,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    Recorder commands;
    test::Frame frame(device);
    auto& graph=frame.graph;
    std::array<std::array<uint32_t,2>,2> words{{{3,7},{2,11}}};
    auto constants=[&](size_t i){return std::as_bytes(std::span(words[i]));};
    Id old;
    for(unsigned row=0;row<5;++row){
        graph.reset();pool.begin(graph,0);
        auto source=pool.bind(first),vertices=pool.bind(v),indices=pool.bind(ix),target=pool.bind(c);
        auto one=pool.bind(a),two=pool.bind(b);
        if(old)reject([&]{graph.resolve({old,Use::StorageRead});});
        old=source;
        pool.upload(source,std::as_bytes(std::span(*transform.description().resources[0].initial)));
        pool.upload(vertices,std::as_bytes(std::span(*direct.description().resources[0].initial)));
        pool.upload(indices,std::as_bytes(std::span(*direct.description().resources[1].initial)));
        Binding input{source,Use::StorageRead};
        std::array<Binding,2> outputs{{{one,Use::StorageWrite},{two,Use::StorageWrite}}};
        graph.cut("Begin host commands",[&](VkCommandBuffer cmd){commands.begin(device,cmd);});
        if(!row)graph.cut("Bad ranges",[&](VkCommandBuffer){
            std::array<Parameter,2> invalid{Parameter::buffer(graph.resolve(input)),{}};
            reject([&]{commands.dispatch(compute,invalid,{{2,1,1}});});
            reject([&]{commands.dispatch(compute,invalid,{{2,1,1}},constants(0));});
            reject([&]{commands.dispatch(compute,invalid,{{UINT32_MAX,1,1}},constants(0));});
            reject([&]{commands.dispatch(graphics,{},{{1,1,1}});});
        });
        for(size_t i=0;i<2;++i)graph.task("Apply",Kind::Compute,{input,outputs[i]},[&,i](VkCommandBuffer cmd){
            auto read=Parameter::buffer(graph.resolve(input));
            if(row>=3)read.identity=0;
            std::array args{read,Parameter::buffer(graph.resolve(outputs[i]))};
            if(row==3){
                commands.dispatch(compute,args,{{2,1,1}},constants(i));
                return;
            }
            // Changing only the constants must work without allocating a
            // second set. A borrowed buffer with identity zero forces one.
            auto ordered=commands.sequence();
            ordered.bind(compute,args,constants(1-i));
            auto bad=args;
            bad[1].bytes.range=0;
            reject([&]{ordered.bind(compute,bad,constants(i));});
            reject([&]{ordered.bind(compute,args);});
            const auto before=commands.descriptorWrites();
            ordered.bind(compute,args,constants(i));
            ensure((commands.descriptorWrites()!=before)==(row==4),"Wrong consecutive descriptor reuse");
            Dispatch{{2,1,1}}.record(cmd);
        });
        Binding stream{vertices,Use::Vertex},elements{indices,Use::Index},image{target,Use::Color};
        auto view=pool.view(image,VK_IMAGE_VIEW_TYPE_2D);
        graph.task("Two sides",Kind::Graphics,{stream,elements,image},[&](VkCommandBuffer cmd){
            const auto color=Rendering::attachment(view,false,wire::RenderLoad::Clear,true);
            Rendering{{8,4},0,std::span(&color,1)}.begin(cmd,VkRect2D{{0,0},{4,4}});
            auto ordered=commands.sequence();
            ordered.bind(graphics,{});
            auto vb=graph.resolve(stream);
            Draw::vertices(cmd,vb.handle,vb.offset+32);
            Draw::indices(cmd,graph.resolve(elements).handle);
            Draw{3,1,0,0,-1}.record(cmd,true);
            Rendering::viewport(cmd,{{4,0},{4,4}});
            ordered.bind(graphics,{});
            Draw::vertices(cmd,vb.handle,vb.offset);
            Draw{3,1,1}.record(cmd);
            Rendering::end(cmd);
        });
        const auto left=pool.readback(one),right=pool.readback(two),pixels=pool.readImage({target});
        const auto before=commands.descriptorWrites();
        frame.submit(pool);
        if(row==1)cache.clear();
        frame.finish(pool,0);
        auto check=[](std::span<const std::byte> data,size_t n,uint32_t scale,uint32_t bias){
            ensure(data.size()==n*4,"Missing host graph result");
            for(size_t i=0;i<n;++i){
                uint32_t value;
                std::memcpy(&value,data.data()+i*4,4);
                ensure(value==i*scale+bias,"Descriptor overwritten within recording");
            }
        };
        check(pool.read(left),19,3,7);check(pool.read(right),19,2,11);
        check(pool.read(pixels),32,0,0xff0000ffu);
        const auto changes=commands.descriptorWrites()-before;
        ensure(changes==(row==0?4:row==3?2:row==4?7:0),"Stale or unnecessarily rewritten descriptors");
    }
    ensure(frame.submissions==5,"Embedded execution submitted extra work");
    std::printf("embedded submissions=%u writes=%llu shared=2\n",frame.submissions,commands.descriptorWrites());
}
}
