// Included inside studio::gpu with the private allocation and slot types.
namespace {
bool sameRange(const VkImageSubresourceRange& a,const VkImageSubresourceRange& b){
    return a.aspectMask==b.aspectMask&&a.baseMipLevel==b.baseMipLevel&&a.levelCount==b.levelCount&&
           a.baseArrayLayer==b.baseArrayLayer&&a.layerCount==b.layerCount;
}
VkExtent2D mipSize(const ImageView& image,uint32_t level){
    return {std::max(1u,image.extent.width>>level),std::max(1u,image.extent.height>>level)};
}
VkDeviceSize sizeOf(const ImageView& image,VkExtent2D extent,uint32_t layers,uint32_t depth){
    require(supportedFormat(image.format),"Transfer needs a supported single-plane format");
    return imageBytes(image.format,{extent.width,extent.height,depth},layers,image.samples);
}
VkDeviceSize sizeOf(const ImageView& image,const VkImageSubresourceRange& range){
    VkDeviceSize total{};
    for(uint32_t m=0;m<range.levelCount;++m){
        auto size=sizeOf(image,mipSize(image,m+range.baseMipLevel),range.layerCount,image.shape.slices(m+range.baseMipLevel));
        require(size<=UINT64_MAX-total,"Image transfer size overflow");
        total+=size;
    }
    return total;
}
struct Box {
    Binding access;
    const ImageView& image;
    VkImageSubresourceLayers layers;
    VkOffset3D offset;
    VkExtent3D extent;
    VkDeviceSize bytes;
    VkOffset3D end()const{return {offset.x+int32_t(extent.width),offset.y+int32_t(extent.height),offset.z+int32_t(extent.depth)};}
    uint64_t pixels()const{return uint64_t(extent.width)*extent.height*extent.depth*layers.layerCount;}
    VkBufferImageCopy pixelsRegion()const{
        require(image.samples==1,"Resolve a multisample image before buffer transfer");
        return {0,0,0,layers,offset,extent};
    }
};
Box box(const Graph& graph,ImageRegion region,Use use){
    const auto& image=graph.resource(region.resource).image;
    Binding access{region.resource,use,0,VK_WHOLE_SIZE,{image.aspect,region.mip,1,region.firstLayer,region.layers}};
    auto range=graph.imageRange(access);
    auto full=mipSize(image,region.mip);
    auto x=region.offset.x,y=region.offset.y;
    require(x>=0&&y>=0&&uint32_t(x)<full.width&&uint32_t(y)<full.height&&
            full.width<=INT32_MAX&&full.height<=INT32_MAX,"Invalid image transfer offset");
    auto extent=region.extent;
    const VkExtent2D remaining{full.width-uint32_t(x),full.height-uint32_t(y)};
    if(!extent.width&&!extent.height)extent=remaining;
    require(extent.width&&extent.height&&extent.width<=remaining.width&&extent.height<=remaining.height,
            "Invalid image transfer extent");
    if(blockTexture(image.format))
        require(blockRange(image.format,region.offset,extent,full),"Texture region splits a compression block");
    auto slices=image.shape.slices(region.mip);
    require(region.z<slices&&slices<=INT32_MAX&&region.depth<=slices-region.z,"Invalid image transfer slice");
    auto depth=region.depth?region.depth:slices-region.z;
    if(use==Use::CopyDst&&(extent.width!=full.width||extent.height!=full.height||depth!=slices))access.use=Use::CopyUpdate;
    return {access,image,{range.aspectMask,range.baseMipLevel,range.baseArrayLayer,range.layerCount},{x,y,int32_t(region.z)},
            {extent.width,extent.height,depth},sizeOf(image,extent,range.layerCount,depth)};
}
void sameShape(const Box& a,const Box& b){
    require(a.image.format==b.image.format&&a.layers.aspectMask==b.layers.aspectMask&&
            bool(a.image.shape.depth)==bool(b.image.shape.depth)&&a.extent.depth==b.extent.depth&&
            a.layers.layerCount==b.layers.layerCount&&a.extent.width==b.extent.width&&a.extent.height==b.extent.height,
            "Image transfers require matching format, aspect, layer count and extent");
}
}
VkImageView Resources::Impl::aliasView(Physical& physical,VkImageSubresourceRange range,VkImageViewType type,const char* name){
    auto& image=physical.image;
    auto baseType=image.shape.baseType(image.layers);
    if(type==baseType&&range.layerCount==image.layers&&range.levelCount==image.mips){
        require(bool(image.view),"Missing image view");
        ++stats.viewHits;
        return image.view;
    }
    for(const auto& alias:physical.aliases)if(type==alias.type&&sameRange(alias.range,range)){
        ++stats.viewHits;
        return alias.owner.view;
    }
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.viewType=type;info.image=image.handle;info.format=image.format;info.subresourceRange=range;
    Alias alias{type,range};
    alias.owner.device=image.device;
    STUDIO_VK(vkCreateImageView(image.device,&info,nullptr,&alias.owner.view));
    if(debugNames){
        const auto label=std::format("{} [layer {}+{}, mip {}+{}]",name,range.baseArrayLayer,range.layerCount,
                                     range.baseMipLevel,range.levelCount);
        device.debugLabels.name(image.device,VK_OBJECT_TYPE_IMAGE_VIEW,alias.owner.view,label.c_str());
    }
    physical.aliases.push_back(std::move(alias));
    ++stats.views;
    return physical.aliases.back().owner.view;
}
namespace {
constexpr auto srcLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr auto dstLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
}
VkImageView Resources::view(const Binding& b,VkImageViewType type){
    auto& p=*impl;auto& g=p.graph();auto range=g.imageRange(b);
    const auto& root=g.resource(b.resource);
    const auto& descriptor=root.image;
    require(descriptor.shape.accepts(type,range.baseArrayLayer,range.layerCount)&&
            (type!=VK_IMAGE_VIEW_TYPE_CUBE_ARRAY||p.device.images.cubeArray),
            "Incompatible image view or unavailable cube arrays");
    uint32_t index=b.resource.index;
    if(index>=p.images.size()||!p.images[index]){
        auto& slot=p.slot();
        if(index<slot.samplesById.size()&&slot.samplesById[index]){
            const auto& sample=slot.samplesById[index]->sampled;
            require(b.use==Use::Sample,"Incompatible published image view");
            if(type==sample.type&&range.layerCount==sample.layers&&range.levelCount==sample.mips){
                ++p.stats.viewHits;
                return sample.view;
            }
            require(bool(sample.scope),"Unpublished image range or view type");
            auto physical=sample.scope->storage.lock();
            require(physical&&physical->published,"Released published image");
            // Graph ranges are relative to the restricted publication, not
            // the underlying allocation. imageRange already checked the end.
            range.baseArrayLayer+=sample.scope->range.baseArrayLayer;
            range.baseMipLevel+=sample.scope->range.baseMipLevel;
            std::lock_guard lock(physical->published->mutex);
            return p.aliasView(*physical,range,type,root.name);
        }
        throw std::invalid_argument("View requires a pool-owned or published image");
    }
    require(b.use==Use::Sample||b.use==Use::StorageRead||b.use==Use::StorageWrite||b.use==Use::StorageUpdate||
            b.use==Use::Color||b.use==Use::Depth,"The selected access does not need an image view");
    require(b.use==Use::Sample||range.levelCount==1,"Select one mip for storage and attachment views");
    auto& physical=*p.images[index];
    if(!physical.published)return p.aliasView(physical,range,type,root.name);
    std::lock_guard lock(physical.published->mutex);
    return p.aliasView(physical,range,type,root.name);
}
SampledImage Resources::sampleView(Index index,const Binding& b,VkImageViewType type){
    auto& p=*impl;
    auto& a=p.spec(index);
    require(!a.outputs.empty()&&a.image&&b.use==Use::Sample&&p.slot().cells.at(index).id.index==b.resource.index,
            "Missing published image allocation");
    auto& physical=a.outputs[a.owner==Owner::Static?0:p.current];
    const auto range=p.graph().imageRange(b);
    const auto primary=view(b,type);
    auto& im=physical->image;
    auto shape=im.shape;
    if(shape.depth)shape.depth=shape.slices(range.baseMipLevel);
    shape.cube=shape.cube&&range.baseArrayLayer%6==0&&range.layerCount%6==0;
    SampledImage result{im.handle,primary,type,im.format,mipSize(p.graph().resource(b.resource).image,range.baseMipLevel),
        im.aspect,range.layerCount,uint32_t(im.samples),range.levelCount,shape};
    if(!physical->published)return result;
    auto& entries=physical->published->scopes;
    for(const auto& scope:entries)if(scope->view==primary){
        result.scope=scope;
        return result;
    }
    result.scope=entries.emplace_back(std::make_shared<ImageScope>(ImageScope{physical,primary,type,range}));
    return result;
}
void Resources::clearColor(Id id,VkClearColorValue color,VkImageSubresourceRange range){
    auto& p=*impl;auto& g=p.graph();
    Binding b{id,Use::CopyDst,0,VK_WHOLE_SIZE,range};
    const auto& image=g.resource(id).image;
    Transfer op{};op.target=image.handle;op.range=g.imageRange(b);op.value.color=color;
    require(op.range.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&!blockTexture(image.format),"Expected uncompressed color");
    auto bytes=sizeOf(image,op.range);
    p.operation("Color clear",{b},op,[](VkCommandBuffer cmd,const Transfer& transfer){
        vkCmdClearColorImage(cmd,transfer.target,dstLayout,&transfer.value.color,1,&transfer.range);
    });
    p.pending.filledBytes+=bytes;
}
void Resources::clearDepth(Id id,float depth,VkImageSubresourceRange range){
    auto& p=*impl;auto& g=p.graph();
    Binding b{id,Use::CopyDst,0,VK_WHOLE_SIZE,range};
    const auto& image=g.resource(id).image;
    Transfer op{};op.target=image.handle;op.range=g.imageRange(b);op.value.depthStencil={depth,0};
    require(op.range.aspectMask==VK_IMAGE_ASPECT_DEPTH_BIT&&depth>=0&&depth<=1,"Invalid depth clear");
    auto bytes=sizeOf(image,op.range);
    p.operation("Depth clear",{b},op,[](VkCommandBuffer cmd,const Transfer& transfer){
        vkCmdClearDepthStencilImage(cmd,transfer.target,dstLayout,&transfer.value.depthStencil,1,&transfer.range);
    });
    p.pending.filledBytes+=bytes;
}
void Resources::uploadImage(ImageRegion target,std::span<const std::byte> data){
    auto& p=*impl;auto& g=p.graph();auto dst=box(g,target,Use::CopyDst);
    Transfer op{};op.target=dst.image.handle;op.pixels=dst.pixelsRegion();
    require(data.size()==dst.bytes&&dst.bytes<=p.device.maxBufferSize,"Invalid tightly packed image upload size");
    auto& host=p.stage(dst.bytes,false);
    host.buffer.write(data.data(),data.size());
    op.buffer=host.buffer.handle;
    auto id=g.buffer("Image upload staging",{op.buffer,0,dst.bytes,srcUsage},Owner::Upload);
    p.operation("Buffer to image",{{id,Use::CopySrc},dst.access},op,[](VkCommandBuffer cmd,const Transfer& transfer){
        vkCmdCopyBufferToImage(cmd,transfer.buffer,transfer.target,dstLayout,1,&transfer.pixels);
    });
    p.pending.uploadBytes+=dst.bytes;
}
namespace {
Box readView(const Graph& g,const Device& d,ImageRegion region){
    auto src=box(g,region,Use::CopySrc);
    require(src.image.samples==1,"Resolve a multisample image before buffer transfer");
    require(src.image.aspect==(src.image.format==VK_FORMAT_D32_SFLOAT?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT),
            "Readback aspect disagrees with its format");
    require(src.bytes<=d.maxBufferSize,"Image readback exceeds buffer limit");
    return src;
}
// Keep only the immutable copy parameters. Neither the caller's wrappers
// nor references into the graph's resource vector survive in a callback.
struct ReadPixels {
    VkImage image;
    VkBuffer buffer;
    VkImageSubresourceLayers layers;
    VkOffset3D origin;
    VkExtent3D size;
    void operator()(VkCommandBuffer cmd)const{
        VkBufferImageCopy cp{0,0,0,layers,origin,size};
        vkCmdCopyImageToBuffer(cmd,image,srcLayout,buffer,1,&cp);
    }
};
void scheduleRead(Graph& g,const Box& src,const Buffer& target,const char* label){
    const ReadPixels copy{src.image.handle,target.handle,src.layers,src.offset,src.extent};
    const auto out=gpu::bind(g,label,target,Owner::Readback,0,src.bytes);
    g.task(label,Kind::Copy,{src.access,{out,Use::CopyDst}},copy);
    g.task("Host visibility",Kind::Copy,{{out,Use::HostRead}},[](VkCommandBuffer){});
}
}
uint64_t readPixels(Graph& g,Device& d,Id input,Buffer& dst,const char* label){
    require(g.queue().sameQueue(d.graphQueue()),"Image readback needs its own device and queue");
    const auto src=readView(g,d,{input});
    if(dst.handle){
        require(dst.mapped&&dst.allocator==d.allocator&&(dst.usage&dstUsage),
                "Image readback needs a mapped transfer destination on this device");
        if(dst.bytes<src.bytes)
            for(const auto& r:g.resources())require(r.buffer.handle!=dst.handle,"Cannot replace a bound readback buffer");
    }
    if(dst.bytes<src.bytes)dst=d.buffer(src.bytes,dstUsage,true,true);
    scheduleRead(g,src,dst,label);
    return src.bytes;
}
ReadTicket Resources::readImage(ImageRegion source){
    auto& p=*impl;auto& g=p.graph();const auto src=readView(g,p.device,source);
    auto& host=p.stage(src.bytes,true);
    scheduleRead(g,src,host.buffer,"Image to buffer");
    p.pending.readbackBytes+=src.bytes;
    return {p.current,p.slot().downloaded-1,p.slot().generation,host.buffer.identity};
}
void Resources::copyImage(ImageRegion source,ImageRegion target){
    auto& p=*impl;auto& g=p.graph();
    auto src=box(g,source,Use::CopySrc),dst=box(g,target,Use::CopyDst);
    sameShape(src,dst);
    require(src.image.samples==dst.image.samples,"Image copy sample counts differ");
    Transfer op{};op.source=src.image.handle;op.target=dst.image.handle;
    op.copy={src.layers,src.offset,dst.layers,dst.offset,src.extent};
    p.operation("Image copy",{src.access,dst.access},op,[](VkCommandBuffer cmd,const Transfer& transfer){
        vkCmdCopyImage(cmd,transfer.source,srcLayout,transfer.target,dstLayout,1,&transfer.copy);
    });
    p.pending.copiedBytes+=src.bytes;
}
void Resources::blitImage(ImageRegion source,ImageRegion target,VkFilter filter){
    auto& p=*impl;auto& g=p.graph();
    auto src=box(g,source,Use::CopySrc),dst=box(g,target,Use::CopyDst);
    auto a=src.image.format,b=dst.image.format;
    const auto features=p.features(a);
    require(!blockTexture(a)&&!blockTexture(b)&&src.image.samples==1&&dst.image.samples==1&&
            src.layers.layerCount==dst.layers.layerCount&&bool(src.image.shape.depth)==bool(dst.image.shape.depth)&&
            src.layers.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&dst.layers.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT&&
            vkuFormatIsSINT(a)==vkuFormatIsSINT(b)&&vkuFormatIsUINT(a)==vkuFormatIsUINT(b)&&
            (features&VK_FORMAT_FEATURE_BLIT_SRC_BIT)&&(p.features(b)&VK_FORMAT_FEATURE_BLIT_DST_BIT)&&
            (filter==VK_FILTER_NEAREST||(filter==VK_FILTER_LINEAR&&(features&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))),
            "Incompatible image blit, format or filter");
    Transfer op{};op.source=src.image.handle;op.target=dst.image.handle;op.filter=filter;
    op.blit={src.layers,{src.offset,src.end()},dst.layers,{dst.offset,dst.end()}};
    p.operation("Image blit",{src.access,dst.access},op,[](VkCommandBuffer cmd,const Transfer& transfer){
        vkCmdBlitImage(cmd,transfer.source,srcLayout,transfer.target,dstLayout,1,&transfer.blit,transfer.filter);
    });
    p.pending.blitPixels+=dst.pixels();
}
void Resources::resolveImage(ImageRegion source,ImageRegion target){
    auto& p=*impl;auto& g=p.graph();
    auto src=box(g,source,Use::CopySrc),dst=box(g,target,Use::CopyDst);
    sameShape(src,dst);
    require(src.image.samples>1&&dst.image.samples==1&&src.layers.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT,
            "Resolve needs multisample color input and a single-sample destination");
    Transfer op{};op.source=src.image.handle;op.target=dst.image.handle;
    op.resolve={src.layers,src.offset,dst.layers,dst.offset,src.extent};
    p.operation("Color resolve",{src.access,dst.access},op,[](VkCommandBuffer cmd,const Transfer& transfer){
        vkCmdResolveImage(cmd,transfer.source,srcLayout,transfer.target,dstLayout,1,&transfer.resolve);
    });
    p.pending.resolvePixels+=dst.pixels();
}
