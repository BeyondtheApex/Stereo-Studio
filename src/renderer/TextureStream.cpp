#include "TextureStream.hpp"
#include "Compiled.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include "gpu/Allocations.hpp"

namespace studio::render {
using namespace gpu;

namespace {
struct TextureLayout {
    uint32_t port;
    const wire::RenderResource target;
    const VkFormat format;
    uint64_t size{};
    VkImageViewType type=VK_IMAGE_VIEW_TYPE_MAX_ENUM;
    bool subviews{};
    wire::RenderSemantic semantic;
    std::vector<size_t> levels;
    TextureLayout(const Plan::Data& plan,uint32_t index,uint64_t limit):
        port(index),target(plan.ir.resources[index]),format(plan.storage[index].format){
        ensure(format&&target.samples==1,"Texture stream needs a single-sample image input");
        semantic=target.semantic;
        const auto shape=imageShape(target);
        for(const auto& step:plan.work)for(const auto& a:step.arguments){
            if(a.type!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE||a.slice.index!=port)continue;
            const bool full=imageLevels(target,a.slice)==target.mips&&a.slice.count==target.layers;
            subviews|=!full||(type!=VK_IMAGE_VIEW_TYPE_MAX_ENUM&&type!=a.imageType);
            if(full)type=a.imageType;
            else if(type==VK_IMAGE_VIEW_TYPE_MAX_ENUM)type=shape.baseType(target.layers);
        }
        ensure(shape.accepts(type,0,target.layers),"Missing sampled texture view");
        for(uint32_t i=0;i<target.mips;++i){
            auto bytes=imageBytes(format,{std::max(1u,target.width>>i),std::max(1u,target.height>>i),shape.slices(i)},target.layers);
            ensure(bytes&&bytes<=limit&&bytes<=SIZE_MAX-size,"Texture level too large");
            levels.push_back(size_t(bytes));
            size+=bytes;
        }
    }
    uint64_t suffix(uint32_t first)const{
        ensure(first<target.mips&&(!first||target.streamMips.value_or(false)),"Invalid texture resident mip");
        auto n=size;
        for(uint32_t i=0;i<first;i++)n-=levels[i];
        return n;
    }
    VkExtent2D extent(uint32_t first)const{
        return {std::max(1u,target.width>>first),std::max(1u,target.height>>first)};
    }
    ImageShape shape(uint32_t first)const{
        auto s=imageShape(target);
        if(s.depth)s.depth=s.slices(first);
        return s;
    }
};
constexpr auto usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;

// Fixed-size streams still use the original rotating pool. Residency changes
// need independently retireable pools because the physical extent changes.
struct Page {
    Resources pool;
    Resources::Index image;
    const uint32_t first;
    uint32_t slot{};
    const uint64_t generation,reservation;
    std::vector<uint8_t> submitted;
    Page(Device& d,const TextureLayout& spec,uint32_t slots,uint32_t firstMip,uint64_t id,uint64_t bytes):
        pool(d,slots),first(firstMip),generation(id),reservation(bytes),submitted(slots){
        const auto& target=spec.target;
        image=pool.image(spec.extent(first),spec.format,usage,target.layers,target.mips-first,
            VK_SAMPLE_COUNT_1_BIT,Owner::Slot,target.name,spec.shape(first));
        pool.allowPublication(image,spec.subviews);
    }
    bool available(){
        for(size_t n=0;n<submitted.size();++n){
            if(!pool.pinned(slot)&&(!submitted[slot]||pool.retire(slot))){
                submitted[slot]=false;
                return true;
            }
            advance();
        }
        return false;
    }
    void advance(){if(++slot==submitted.size())slot=0;}
};

void accumulate(ResourceStats& sum,const ResourceStats& src){
    sum.allocations+=src.allocations;sum.reuses+=src.reuses;
    sum.uploadBytes+=src.uploadBytes;sum.views+=src.views;sum.viewHits+=src.viewHits;
}
}
struct TextureStream::State:TextureLayout {
    Device& device;
    const Queue queue;
    const uint32_t capacity;
    const uint64_t budget;
    const bool fixed;
    uint64_t origin=freshSourceId(),published{},pending{},serial{},reserved{};
    uint32_t currentMip{};
    std::vector<uint64_t> requirements;
    std::vector<std::unique_ptr<Page>> pages;
    Page* recording{};
    Graph* graph{};
    SampledImage sample{};
    ResourceStats retired{};

    State(Device& d,const Plan::Data& plan,uint32_t index,uint32_t slots,uint64_t limit):
        TextureLayout(plan,index,d.maxBufferSize),device(d),queue(d.graphQueue()),capacity(slots),
        budget(limit),fixed(!target.streamMips.value_or(false)&&budget==UINT64_MAX){
        if(fixed)pages.push_back(std::make_unique<Page>(d,*this,slots,0,1,0));
        else pages.reserve(capacity);
    }
    uint64_t required(uint32_t first){
        suffix(first);
        if(requirements.empty())requirements.resize(target.mips);
        if(requirements[first])return requirements[first];
        auto n=allocation::bytes(device,allocation::imageInfo(extent(first),format,usage,
            target.layers,target.mips-first,VK_SAMPLE_COUNT_1_BIT,shape(first)));
        for(uint32_t i=first;i<target.mips;i++){
            auto b=allocation::bytes(device,allocation::bufferInfo(levels[i],VK_BUFFER_USAGE_TRANSFER_SRC_BIT));
            ensure(b<=UINT64_MAX-n,"Texture reservation overflow");
            n+=b;
        }
        return requirements[first]=n;
    }
    uint64_t drop(size_t i){
        const auto& page=*pages[i];
        auto bytes=page.pool.stats().allocatedBytes;
        accumulate(retired,page.pool.stats());
        reserved-=page.reservation;
        pages.erase(pages.begin()+i);
        return bytes;
    }
    Page* select(uint32_t first){
        for(auto& p:pages)if(p->first==first&&p->available())return p.get();
        if(fixed)return nullptr;
        const auto bytes=required(first);
        ensure(bytes<=budget,"Texture revision exceeds resident budget");
        // No side effects on refusal: test whether enough retired pages
        // exist before releasing any cached allocation.
        uint64_t room=budget-reserved,discard=0;
        for(size_t i=0;i<pages.size()&&(room<bytes||(!discard&&pages.size()==capacity));i++){
            if(pages[i]->available()){
                discard|=uint64_t(1)<<i;
                room+=pages[i]->reservation;
            }
        }
        if(room<bytes||(!discard&&pages.size()==capacity))return nullptr;
        for(size_t i=pages.size();i--;)if((discard>>i)&1)drop(i);
        ensure(serial<UINT64_MAX,"Texture generation exhausted");
        pages.push_back(std::make_unique<Page>(device,*this,1,first,++serial,bytes));
        reserved+=bytes;
        return pages.back().get();
    }
    ResourceStats costs()const{
        if(fixed)return pages.front()->pool.stats();
        auto stats=retired;
        for(auto& p:pages){
            const auto& cost=p->pool.stats();
            accumulate(stats,cost);
            stats.allocatedBytes+=cost.allocatedBytes;
        }
        stats.peakBytes=std::max(stats.peakBytes,stats.allocatedBytes);
        return stats;
    }
};

TextureStream::Layout TextureStream::layout(const Plan& plan,std::string_view port,uint32_t first){
    TextureLayout spec(*plan.data_,plan.input(port),SIZE_MAX);
    return {spec.suffix(first),spec.type,spec.subviews};
}
TextureStream::TextureStream(Device& d,const Plan& plan,std::string_view port,uint32_t slots,uint64_t budget){
    ensure(slots&&slots<=64&&budget,"Invalid texture stream capacity or budget");
    state_=std::make_unique<State>(d,*plan.data_,plan.input(port),slots,budget);
}
TextureStream::~TextureStream()=default;
uint64_t TextureStream::bytes(uint32_t first)const{return state_->suffix(first);}
uint64_t TextureStream::required(uint32_t first)const{return state_->required(first);}
uint64_t TextureStream::reclaim(){
    auto& s=*state_;
    ensure(!s.recording,"Cannot reclaim a texture while recording");
    uint64_t released{};
    if(s.currentMip)for(size_t i=s.pages.size();i--;){
        auto& p=*s.pages[i];
        if(p.first<s.currentMip&&p.available())released+=s.drop(i);
    }
    return released;
}
ResourceStats TextureStream::costs()const{return state_->costs();}
bool TextureStream::record(Graph& graph,uint64_t version,std::span<const std::byte> data,uint32_t first){
    auto& s=*state_;
    ensure(!s.recording&&version>s.published&&data.size()==s.suffix(first),"Invalid texture recording, version or size");
    auto* page=s.select(first);
    if(!page)return false;
    auto& pool=page->pool;
    pool.begin(graph,page->slot);
    try{
        const auto id=pool.bind(page->image);
        for(uint32_t i=first;i<s.target.mips;i++){
            pool.uploadImage({id,i-first},data.first(s.levels[i]));
            data=data.subspan(s.levels[i]);
        }
        if(!s.fixed){
            ensure(pool.stats().allocatedBytes<=page->reservation,"Texture allocation exceeded reservation");
            s.retired.peakBytes=s.costs().peakBytes;
        }
        const Binding publish{id,Use::Sample};
        s.sample=pool.sampleView(page->image,publish,s.type);
        s.sample.firstMip=first;
        graph.task("Publish texture",Kind::Publish,{publish},[](VkCommandBuffer){});
    }catch(...){
        pool.cancel();
        throw;
    }
    s.pending=version;s.recording=page;s.graph=&graph;
    return true;
}
Input TextureStream::publish(TimelinePoint point){
    auto& s=*state_;
    ensure(s.recording,"No texture recording to publish");
    auto& page=*s.recording;
    page.pool.submitted(point);
    s.recording=nullptr;s.graph=nullptr;
    s.published=s.pending;s.currentMip=page.first;
    page.submitted[page.slot]=true;
    Producer from{s.queue,{VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_WRITE_BIT},
                  s.published,s.origin,page.generation+page.slot,point};
    auto lease=page.pool.retainOutput(page.image,page.slot);
    page.advance();
    return {s.port,{},from,std::move(lease),s.sample,s.semantic,Select::Submitted};
}
void TextureStream::cancel(Graph& graph){
    auto& s=*state_;
    ensure(s.graph==&graph&&!graph.completion(),"Cannot cancel a different or submitted texture graph");
    s.recording->pool.cancel();
    s.recording=nullptr;s.graph=nullptr;
}

struct TextureSlots::State {
    struct Row {
        uint32_t port;
        TextureIndex id{};
        Input current{};
        std::weak_ptr<const void> readers;
    };
    std::shared_ptr<const Plan::Data> plan;
    std::vector<Row> rows;
    const uint64_t owner=freshSourceId();
    uint64_t serial{};
    Row& checked(TextureIndex id){
        ensure(id.index<rows.size(),"Texture index out of range");
        auto& row=rows[id.index];
        ensure(id==row.id&&row.current.indexLease,"Stale texture index");
        return row;
    }
};
TextureSlots::TextureSlots(const Plan& plan,std::string_view step,uint32_t binding):
    state_(std::make_unique<State>()){
    auto& s=*state_;
    s.plan=plan.data_;
    for(const auto& pass:s.plan->work){
        if(!std::visit([&](const auto& item){return item.name==step;},
            s.plan->ir.steps[pass.index].value))continue;
        for(const auto& a:pass.arguments)if(a.binding==binding){
            auto port=a.slice.index;
            ensure(a.table&&a.element==s.rows.size()&&s.plan->ir.resources.at(port).external&&
                std::ranges::find(s.rows,port,&State::Row::port)==s.rows.end(),
                "Texture indices require distinct external table ports");
            s.rows.push_back({port});
        }
    }
    ensure(!s.rows.empty(),"Missing active texture table");
}
TextureSlots::~TextureSlots()=default;
uint32_t TextureSlots::size()const{return uint32_t(state_->rows.size());}
std::optional<TextureIndex> TextureSlots::publish(uint32_t index,Input value){
    auto& s=*state_;
    ensure(index<s.rows.size(),"Texture index out of range");
    auto& row=s.rows[index];
    const auto& resource=s.plan->ir.resources[row.port];
    auto& from=value.producer;
    ensure(!row.current.indexLease,"Occupied texture index");
    ensure(value.lease&&!value.indexLease&&from.origin&&from.generation&&from.version&&from.ready&&
        !from.external&&value.semantic==resource.semantic&&
        compatibleSample(value,resource,s.plan->storage[row.port].format),"Invalid texture index publication");
    if(!row.readers.expired())return {};
    ensure(s.serial<UINT64_MAX,"Texture index generation exhausted");
    const TextureIndex id{index,s.owner,s.serial+1};
    value.indexLease=std::make_shared<const TextureIndex>(id);
    value.port=row.port;
    ++s.serial;
    row.readers=value.indexLease;
    row.current=std::move(value);
    row.id=id;
    return id;
}
Input TextureSlots::get(TextureIndex id)const{return state_->checked(id).current;}
void TextureSlots::release(TextureIndex id){state_->checked(id).current={};}
} // namespace studio::render
