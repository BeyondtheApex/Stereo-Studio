#include "Images.hpp"
#include "assets/Inputs.hpp"
#include "gpu/graph/Commands.hpp"
#include "renderer/TextureStream.hpp"
#include <algorithm>
#include <map>
#include <ostream>

namespace studio::host::bindings {
namespace {
using Bytes=std::vector<uint8_t>;
struct Payload {
    assets::Digest digest;
    Bytes bytes;
};
struct Page {
    double t;
    std::shared_ptr<const Payload> data;
    uint32_t firstMip;
    bool operator==(const Page& other)const{
        return t==other.t&&firstMip==other.firstMip&&data->digest==other.data->digest;
    }
};
struct Resident {
    render::TextureStream texture;
    render::Input current;
    size_t index=SIZE_MAX;
    uint64_t publications{},hits{};
    render::Sample sample{};
    Resident(Device& d,const render::Plan& plan,const std::string& port,uint64_t budget):
        texture(d,plan,port,3,budget){}
};
struct Track {
    std::string key;
    render::Plan plan;
    std::string port;
    size_t slot,selected{};
    render::TextureStream::Layout layout;
    std::vector<Page> pages;
    std::shared_ptr<Resident> live;
    uint64_t budget=UINT64_MAX;
    bool streaming{};

    void admit(Device& d){
        live=std::make_shared<Resident>(d,plan,port,budget);
        if(budget==UINT64_MAX)return;
        // A frame can skip arbitrarily many samples. Any two distinct
        // versions must fit while retaining the last published version.
        uint64_t largest{},second{};
        const Payload* primary{};
        for(auto& page:pages){
            if(page.data.get()==primary)continue;
            auto bytes=live->texture.required(page.firstMip);
            if(bytes>largest){
                second=largest;largest=bytes;primary=page.data.get();
            }else second=std::max(second,bytes);
        }
        ensure(largest<=budget&&second<=budget-largest,"Texture revisions exceed resident budget "+key);
    }

    const wire::RenderResource& shape()const{
        return plan.description().resources.at(plan.input(port));
    }
    bool compatible(const Track& old)const{
        return layout==old.layout&&shape()==old.shape()&&pages==old.pages&&budget==old.budget;
    }
    bool changed(const render::Sample& sample){
        while(selected+1<pages.size()&&pages[selected+1].t<=sample.seconds)++selected;
        // Content can be held over many frames, or reached under another
        // filename. The admitted payload table interns equal bytes.
        return live->index==SIZE_MAX||pages[live->index].data!=pages[selected].data||
            pages[live->index].firstMip!=pages[selected].firstMip;
    }
};
}

struct Images::State {
    std::vector<Track> tracks;
    std::vector<Track*> dirty;
    std::unique_ptr<gpu::Commands> commands;
    uint32_t slot{};
    static constexpr uint32_t slots=3;
    uint64_t cpuBytes{},submissions{},residentPeak{},overlap{};
    uint64_t retiredCalls{},retiredHits{},retiredBytes{},reclaimed{},deferred{};
    bool streaming{};

    State(Registry& r,std::span<const wire::RendererImage> sources){
        std::map<std::filesystem::path,std::shared_ptr<const Payload>> paths;
        std::map<assets::Digest,std::shared_ptr<const Payload>> unique;
        tracks.reserve(sources.size());
        dirty.reserve(sources.size());
        for(auto& source:sources){
            auto& entry=tracks.emplace_back(Track{source.unit+"/"+source.port,r.plan(source.unit),source.port,
                                                 r.slot(source.unit,source.port)});
            entry.layout=render::TextureStream::layout(entry.plan,source.port);
            entry.streaming=entry.shape().streamMips.value_or(false);
            streaming|=entry.streaming;
            if(source.budgetBytes)entry.budget=*source.budgetBytes;
            ensure(source.samples.front().t==0,"Missing initial image sample "+entry.key);
            for(auto& sample:source.samples){
                ensure(entry.pages.empty()||entry.pages.back().t<sample.t,"Unordered texture samples "+entry.key);
                const auto first=sample.firstMip.value_or(0);
                const auto bytes=first?render::TextureStream::layout(entry.plan,source.port,first).bytes:entry.layout.bytes;
                auto file=r.asset(utf8Path(sample.file));
                auto& cached=paths[file];
                if(!cached){
                    ensure(std::filesystem::file_size(file)==bytes,"Wrong packed texture size "+entry.key);
                    assets::Inputs ledger;
                    auto pixels=ledger.read(file,size_t(bytes));
                    auto digest=ledger.files().front().content;
                    auto& page=unique[digest];
                    if(!page){
                        cpuBytes+=pixels.size();
                        page=std::make_shared<Payload>(Payload{digest,std::move(pixels)});
                    }
                    cached=page;
                }
                ensure(cached->bytes.size()==bytes,"Wrong packed texture size "+entry.key);
                entry.pages.push_back({sample.t,cached,first});
            }
        }
    }
    size_t activate(Device& d,const State* old){
        std::map<std::string_view,const Track*> prior;
        if(old){
            submissions=old->submissions;
            deferred=old->deferred;
            reclaimed=old->reclaimed;
            residentPeak=old->residentPeak;
            retiredCalls=old->retiredCalls;
            retiredHits=old->retiredHits;
            retiredBytes=old->retiredBytes;
            for(auto& entry:old->tracks)prior.emplace(entry.key,&entry);
        }
        size_t reused=0;
        for(auto& entry:tracks){
            auto found=prior.find(entry.key);
            if(found!=prior.end()&&entry.compatible(*found->second)){
                entry.live=found->second->live;
                prior.erase(found);
                ++reused;
            }else entry.admit(d);
        }
        for(const auto& previous:prior){
            const auto& live=*previous.second->live;
            const auto costs=live.texture.costs();
            retiredCalls+=live.publications;
            retiredHits+=live.hits;
            retiredBytes+=costs.uploadBytes;
            overlap+=costs.allocatedBytes;
        }
        commands=std::make_unique<gpu::Commands>(d,d.graphQueue(),slots);
        return reused;
    }
    void upload(uint64_t sequence){
        // Never stall a streaming reader. Keep the entire prior set when a
        // replacement cannot yet be admitted, including mixed fixed pages.
        auto retry=[&]{
            return streaming&&std::ranges::all_of(dirty,[](auto item){return item->live->index!=SIZE_MAX;});
        };
        if(!commands->retire(slot)||!commands->begin(slot)){
            ensure(retry(),"Texture command slot still in use");
            ++deferred;
            return;
        }
        auto& graph=commands->graph();
        size_t accepted=0;
        gpu::TimelinePoint point;
        try{
            for(auto entry:dirty){
                auto& page=entry->pages[entry->selected];
                auto pixels=std::as_bytes(std::span(page.data->bytes));
                if(!entry->live->texture.record(graph,sequence,pixels,page.firstMip)){
                    ensure(retry(),"No free texture publication");
                    while(accepted)dirty[--accepted]->live->texture.cancel(graph);
                    commands->cancel();
                    ++deferred;
                    return;
                }
                ++accepted;
            }
            point=commands->commit("renderer-image-inputs");
        }catch(...){
            while(accepted)dirty[--accepted]->live->texture.cancel(graph);
            commands->cancel();
            throw;
        }
        ++submissions;
        slot=(slot+1)%slots;
        for(auto entry:dirty){
            auto& page=*entry->live;
            page.current=page.texture.publish(point);
            page.index=entry->selected;
            ++page.publications;
        }
        uint64_t resident=overlap;
        for(auto& entry:tracks)resident+=entry.live->texture.costs().allocatedBytes;
        residentPeak=std::max(residentPeak,resident);
    }
    void sample(Frame out,const render::Sample& time){
        dirty.clear();
        for(auto& entry:tracks)if(entry.changed(time))dirty.push_back(&entry);
        if(!dirty.empty())upload(time.sequence);
        overlap=0;
        for(auto& entry:tracks){
            auto& resident=*entry.live;
            if(entry.streaming&&resident.current.sample.firstMip)reclaimed+=resident.texture.reclaim();
            auto& current=resident.current;
            auto& input=out[entry.slot].input;
            if(resident.sample!=time&&current.producer.version!=time.sequence)++resident.hits;
            resident.sample=time;
            if(input.producer.origin!=current.producer.origin||input.producer.version!=current.producer.version)
                input=current;
        }
    }
    void report(std::ostream& log)const{
        uint64_t calls=retiredCalls,hits=retiredHits,uploaded=retiredBytes,allocated=0;
        for(auto& entry:tracks){
            auto cost=entry.live->texture.costs();
            calls+=entry.live->publications;
            hits+=entry.live->hits;
            uploaded+=cost.uploadBytes;
            allocated+=cost.allocatedBytes;
        }
        log<<" image_ports="<<tracks.size()<<" image_source_bytes="<<cpuBytes
           <<" image_publications="<<calls<<" image_hits="<<hits<<" image_submissions="<<submissions
           <<" image_uploaded_bytes="<<uploaded<<" image_allocated_bytes="<<allocated
           <<" image_resident_peak="<<residentPeak;
        if(streaming)log<<" image_reclaimed_bytes="<<reclaimed<<" image_deferred="<<deferred;
    }
};

Images::Images(Registry& r,std::span<const wire::RendererImage> sources):state(std::make_unique<State>(r,sources)){}
Images::~Images()=default;
size_t Images::activate(Device& d,const Images* prior){
    return state->activate(d,prior?prior->state.get():nullptr);
}
void Images::sample(Frame out,const render::Sample& time){state->sample(out,time);}
void Images::report(std::ostream& out)const{state->report(out);}
}
