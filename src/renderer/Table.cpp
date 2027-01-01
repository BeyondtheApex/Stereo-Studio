#include "Table.hpp"
#include "Compiled.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include <cstring>

namespace studio::render {
std::array<Input,2> TableView::counted()const{
    ensure(length&&records.lease&&length->lease==records.lease&&
        !records.lease.owner_before(length->lease)&&!length->lease.owner_before(records.lease)&&
        length->port!=records.port&&length->view.handle==records.view.handle&&
        length->view.bytes==4&&!records.view.offset&&records.view.bytes<=length->view.offset,
        "Expected associated record and length ranges");
    auto& a=records.producer;auto& b=length->producer;
    ensure(a.version==b.version&&a.origin==b.origin&&a.generation==b.generation,
        "Mismatched table and length revisions");
    return {records,*length};
}
namespace {
struct Page {
    Buffer data;
    std::vector<std::byte> previous;
    uint32_t count{};
    bool initialized{};
};
struct Target {
    uint32_t index,width;
    VkBufferUsageFlags usage;
};
Target schema(const Plan::Data& data,uint32_t index,uint32_t stride){
    const auto& ir=data.ir.resources[index];
    const auto& spec=data.storage[index];
    ensure(!spec.format&&stride&&stride%4==0&&ir.width%stride==0,"Expected aligned whole records");
    for(const auto& step:data.work){
        if(auto* build=std::get_if<wire::RenderBuild>(&data.ir.steps[step.index].value))
            for(auto& m:build->meshes)if(m.stream.index==index)
                ensure(m.stride==stride&&m.stream.first%stride==0,"Host record does not match geometry stride");
        for(const auto& a:step.arguments)if(a.stride&&a.slice.index==index)
            ensure(a.stride==stride&&a.slice.first%stride==0,"Host record does not match reflected row stride");
    }
    return {index,ir.width,spec.usage};
}
}
struct Table::State {
    Device& device;
    Target target;
    std::optional<Target> length;
    uint32_t stride;
    Tail tail;
    std::vector<std::shared_ptr<Page>> pages;
    uint64_t origin=freshSourceId();
    uint64_t lengthOffset{};
    Revision revision{};
    TransferCost cost{};
    size_t current{};
    State(Device& d,Target t,uint32_t row,uint32_t n,Tail fill)
        :device(d),target(t),stride(row),tail(fill),pages(n){}
    TableView view()const{
        auto& page=pages[current];
        auto& b=page->data;
        const gpu::Producer from{device.graphQueue(),{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},
            revision.sequence,origin,revision.epoch};
        auto input=[&](Target t,VkDeviceSize offset){
            return Input{t.index,{b.handle,offset,t.width,b.usage,{},b.identity,b.concurrent},from,page};
        };
        TableView out{input(target,0),page->count};
        if(length)out.length=input(*length,lengthOffset);
        return out;
    }
    Page& ensurePage(size_t index){
        auto& selected=pages[index];
        if(!selected){
            auto page=std::make_shared<Page>();
            auto usage=target.usage|(length?length->usage:0);
            page->data=device.buffer(length?lengthOffset+4:target.width,usage,true);
            page->previous.resize(target.width);
            selected=std::move(page);++cost.pages;
        }
        return *selected;
    }
    std::optional<TableView> write(Revision next,std::span<const std::byte> src){
        ensure(next.epoch&&next.sequence&&(next.epoch>revision.epoch||
            (next.epoch==revision.epoch&&next.sequence>=revision.sequence)),"Stale host publication");
        ensure(src.size()<=target.width&&src.size()%stride==0&&
            (tail==Tail::Zero||length||src.size()==target.width),"Wrong table record count");
        uint32_t count=uint32_t(src.size()/stride);
        if(next==revision){
            auto& page=*pages[current];
            ensure(page.count==count&&std::ranges::equal(src,std::span(page.previous).first(src.size())),
                "Conflicting payload for the same revision");
            ++cost.hits;
            return view();
        }
        size_t index=current;
        for(size_t visited=0;pages[index]&&pages[index].use_count()>1;++visited){
            if(visited+1==pages.size()){++cost.busy;return {};}
            index=(index+1)%pages.size();
        }
        auto& page=ensurePage(index);
        auto& shadow=page.previous;
        auto send=[&](uint32_t first,uint32_t end){
            if(end==first)return;
            page.data.write(shadow.data()+first,end-first,first);
            cost.uploadedBytes+=end-first;
            ++cost.ranges;
        };
        try{
            if(!page.initialized){
                if(!src.empty())std::memcpy(shadow.data(),src.data(),src.size());
                std::fill(shadow.begin()+src.size(),shadow.end(),std::byte{});
                send(0,target.width);
            }else{
                const uint32_t used=std::max(page.count,count)*stride;
                uint32_t first=used;
                for(uint32_t at=0;at<used;at+=stride){
                    auto row=std::span(shadow).subspan(at,stride);
                    cost.comparedBytes+=stride;
                    bool changed=at>=src.size()?!std::ranges::all_of(row,[](auto b){return b==std::byte{};}):
                        std::memcmp(row.data(),src.data()+at,stride)!=0;
                    if(changed){
                        if(at>=src.size())std::ranges::fill(row,std::byte{});
                        else std::memcpy(row.data(),src.data()+at,stride);
                        first=std::min(first,at);
                    }else if(first!=used){
                        send(first,at);first=used;
                    }
                }
                send(first,used);
            }
            if(length&&(!page.initialized||page.count!=count)){
                page.data.write(&count,4,lengthOffset);
                cost.uploadedBytes+=4;
                ++cost.ranges;
            }
        }catch(...){
            page.initialized=false;
            if(index==current)revision={};
            throw;
        }
        page.count=count;page.initialized=true;
        current=index;revision=next;
        ++cost.publications;
        return view();
    }
};
namespace {
struct Binding {
    Target data;
    std::optional<Target> count;
};
Binding bindTable(const Plan::Data& compiled,const Plan& plan,std::string_view name,uint32_t stride,std::string_view length){
    Binding binding{schema(compiled,plan.input(name),stride)};
    if(!length.empty()){
        auto port=schema(compiled,plan.input(length),4);
        ensure(port.index!=binding.data.index&&port.width==4,"Length port needs one independent uint");
        binding.count=port;
    }
    return binding;
}
}
uint32_t Table::recordCapacity(const Plan& plan,std::string_view name,uint32_t stride,std::string_view length){
    return bindTable(*plan.data_,plan,name,stride,length).data.width/stride;
}
Table::Table(Device& d,const Plan& plan,std::string_view name,uint32_t stride,uint32_t pages,Tail fill,std::string_view length){
    ensure(pages&&pages<=64,"Invalid host table page count");
    auto [data,count]=bindTable(*plan.data_,plan,name,stride,length);
    state_=std::make_unique<State>(d,data,stride,pages,fill);
    if(count){
        const auto& limits=d.props.limits;
        const auto alignment=std::max({VkDeviceSize(4),limits.minStorageBufferOffsetAlignment,limits.minUniformBufferOffsetAlignment});
        state_->lengthOffset=(data.width+alignment-1)/alignment*alignment;
        state_->length=count;
    }
}
Table::~Table()=default;
void Table::reserve(uint32_t count){
    ensure(count<=state_->pages.size(),"Excess host table reservation");
    for(size_t i=0;i<count;++i)state_->ensurePage(i);
}
uint32_t Table::stride()const{return state_->stride;}
uint32_t Table::capacity()const{return state_->target.width/stride();}
std::optional<TableView> Table::latest(Revision id)const{
    if(!id.epoch||!id.sequence||id!=state_->revision)return {};
    ++state_->cost.hits;
    return state_->view();
}
std::optional<TableView> Table::write(Revision id,std::span<const std::byte> rows){return state_->write(id,rows);}
TransferCost Table::costs()const{return state_->cost;}
} // namespace studio::render
