#pragma once
#include "gpu/graph/Transfers.hpp"
#include "gpu/graph/Publications.hpp"
#include "bridge/SharedInputs.hpp"
#include "bridge/PrepareInputs.hpp"
#include "runtime/resources/Records.hpp"
#include <algorithm>

namespace studio::bridge {

// Only resolved consumers allocate pages. Upload directly to distinct
// host-visible frame slots. No temporary staging buffer, transfer submission,
// retained ECS pointer, or lookup by channel name during preparation.
class RecordInputs final {
    using Port=gpu::Publications::Port;
    using Bank=SharedInputs;
    struct Route {
        Port port;
        uint32_t source{},stride{},capacity{};
        std::shared_ptr<Bank> device;
    };
    std::vector<Route> routes;
    struct Page {
        Buffer buffer;
        resources::Version version;
        resources::Rows rows;
        int64_t timestampNs{};
        uint32_t uploaded{};
        StudioSharedSlice slice{};
        Bank::State readiness{};
    };
public:
    struct Plan {
        std::vector<uint32_t> requested;
        std::vector<Route> selected;
        std::vector<uint32_t> devices;
        std::vector<Page> pages;
        uint64_t reserved{};
        bool empty()const noexcept{return requested.empty();}
    private:
        std::span<Page> slot(uint32_t index){
            auto n=selected.size();
            if(!n||index>=pages.size()/n)throw std::invalid_argument("Invalid upload page");
            return std::span(pages).subspan(index*n,n);
        }
    public:
        uint64_t upload(uint32_t index,uint64_t display,const resources::Records& records){
            auto dest=slot(index);
            if(!display||records.display!=display||!records.world||!records.generation||
               records.views.size()!=selected.size())throw std::invalid_argument("Mismatched record snapshot");
            // A bad trailing source cannot partially advance the page.
            for(size_t i=0;i<dest.size();++i){
                const auto& in=records.views[i];
                const auto& r=selected[i];
                const auto& v=in.version;
                const auto& prior=dest[i];
                const bool same=v.world==prior.version.world&&v.generation==prior.version.generation;
                if(in.source!=r.source||v.world!=records.world||v.generation!=records.generation||v.revision||
                   (!v.sequence&&in.rows.count)||in.rows.strideBytes!=r.stride||
                   in.rows.count>r.capacity||in.timestampNs<0||
                   (same&&v.sequence<prior.version.sequence)||
                   (v==prior.version&&(in.rows!=prior.rows||in.timestampNs!=prior.timestampNs||
                        in.device.slot!=prior.slice.slot||in.device.ready!=prior.slice.ready)))
                    throw std::invalid_argument("Stale or malformed records");
                if(r.device){
                    if(!in.data.empty()||in.rows.firstByte!=in.device.firstByte||in.rows.firstByte%4||
                       !in.rows.fits(uint64_t(r.stride)*r.capacity)||!r.device->contains(in.device.slot)||
                       bool(in.rows.count)!=bool(in.device.ready)||(!in.rows.count&&(in.rows.firstByte||in.device.slot)))
                        throw std::invalid_argument("Invalid shared record slice");
                }else if(in.rows.firstByte||in.rows.bytes()!=in.data.size()||
                         in.device.ready||in.device.firstByte||in.device.slot)
                    throw std::invalid_argument("Invalid host record bytes");
            }
            uint64_t bytes=0;
            for(size_t i=0;i<dest.size();++i){
                const auto& in=records.views[i];
                auto& page=dest[i];
                page.uploaded=0;
                if(in.version==page.version)continue;
                if(selected[i].device)page.slice=in.device;
                else if(!in.data.empty()){
                    page.buffer.write(in.data.data(),in.data.size());
                    page.uploaded=uint32_t(in.data.size());
                }else if(page.rows.count){
                    // Count zero exposes only one zero word to Vulkan.
                    const uint32_t zero=0;
                    page.buffer.write(&zero,sizeof(zero));
                    page.uploaded=sizeof(zero);
                }
                page.version=in.version;
                page.rows=in.rows;
                page.timestampNs=in.timestampNs;
                bytes+=page.uploaded;
            }
            return bytes;
        }
        void publish(gpu::Graph& graph,gpu::Publications& catalog,uint32_t index,gpu::Resources* pool=nullptr){
            auto pages=slot(index);
            for(size_t i=0;i<pages.size();++i){
                auto& page=pages[i];
                auto& route=selected[i];
                auto version=page.version;
                auto rows=page.rows;
                gpu::Id id;
                page.readiness=Bank::State::Empty;
                if(route.device&&rows.count){
                    if(!pool)throw std::logic_error("Missing device lease pool");
                    page.readiness=route.device->acquire(*pool,page.slice,page.version,id);
                    if(!id){
                        // The logical offer survives a miss. An unready or
                        // returned allocation must never become a descriptor.
                        version.sequence=0;
                        rows.count=0;rows.firstByte=0;
                    }
                }
                if(!id)id=gpu::bind(graph,"Published records",page.buffer,gpu::Owner::Upload);
                catalog.publish(graph,route.port,{id,version,rows});
            }
        }
        void committed(uint32_t index)const noexcept{
            for(auto i:devices){
                const auto& page=pages[index*selected.size()+i];
                if(page.readiness==Bank::State::Ready)selected[i].device->committed(page.slice);
            }
        }
        template<class F> void observe(uint32_t index,F&& fn){
            auto pages=slot(index);
            for(size_t i=0;i<pages.size();++i){
                auto& page=pages[i];
                fn(requested[i],page.version,page.rows,page.timestampNs,page.uploaded,page.slice,page.readiness);
            }
        }
    };

    void install(gpu::Publications& catalog,std::span<const resources::RecordSource> table){
        if(!routes.empty())throw std::logic_error("Record sources already installed");
        for(uint32_t i=0;i<table.size();++i){
            auto& s=table[i];
            // CPU-only channels using arbitrary byte layouts stay local.
            if(!gpu::Publications::compatible(s.name,s.format,s.stride)){
                if(s.device)throw std::invalid_argument("Invalid shared record source");
                continue;
            }
            if(!s.capacity||uint64_t(s.stride)*s.capacity>UINT32_MAX)
                throw std::invalid_argument("Invalid record source capacity");
            auto device=s.device?std::make_shared<Bank>(s):nullptr;
            routes.push_back({catalog.declare(s.name,s.format,s.stride,true),i,s.stride,s.capacity,std::move(device)});
        }
    }
    PrepareInputs prepare()const{
        std::vector<std::shared_ptr<Bank>> devices;
        for(auto& route:routes)if(route.device)devices.push_back(route.device);
        return Bank::prepare(devices);
    }
    Plan compile(Device& device,std::span<const Port> inputs,uint32_t slots,bool startup=false)const{
        Plan plan;
        for(auto& route:routes)if(std::ranges::find(inputs,route.port)!=inputs.end()){
            auto bytes=uint64_t(route.capacity)*route.stride;
            if(!slots||bytes>device.props.limits.maxStorageBufferRange)
                throw std::invalid_argument("Record source exceeds storage buffer range");
            plan.selected.push_back(route);
            plan.requested.push_back(route.source);
            if(route.device){
                route.device->connect(device,startup);
                plan.devices.push_back(uint32_t(plan.selected.size()-1));
            }
            plan.reserved+=(route.device?4:bytes)*slots;
        }
        plan.pages.reserve(plan.selected.size()*slots);
        for(uint32_t i=0;i<slots;++i)for(auto& r:plan.selected){
            auto& page=plan.pages.emplace_back();
            page.buffer=device.buffer(r.device?4:uint64_t(r.capacity)*r.stride,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,true);
            const uint32_t zero=0;
            page.buffer.write(&zero,sizeof(zero));
        }
        return plan;
    }
};
} // namespace studio::bridge
