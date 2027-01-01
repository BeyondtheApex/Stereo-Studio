#pragma once
#include "Graph.hpp"
#include "core/ResourceView.hpp"
#include <atomic>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace studio::gpu {

// Only a view, never a second owner. The upload slot, graph resource pool,
// or publisher lease keeps the allocation alive through queue completion.
struct Publication {
    Id id;
    resources::Version version;
    resources::Rows rows;
    uint32_t statusByte=UINT32_MAX; // Optional status word. Zero means readable.
    // A pair transformation retains its two source sequences. The upper
    // endpoint is version.sequence. Display identity is diagnostic only.
    uint64_t lowerSequence{},displayVersion{};
};

// Cold names map to immutable port numbers. Each recording publishes graph
// ids, not pointers into a relocating vector or handles serialized in an IR.
// No clearing pass: a missed publication has an earlier graph generation.
class Publications final {
public:
    class Port {
        friend class Publications;
        uint64_t owner_{};
        uint32_t index_=~0u;
        Port(uint64_t owner,uint32_t index):owner_(owner),index_(index){}
    public:
        Port()=default;
        bool operator==(const Port&)const noexcept=default;
    };
    Publications()=default;
    Publications(const Publications&)=delete;
    Publications& operator=(const Publications&)=delete;

    static bool compatible(std::string_view source,std::string_view format,uint32_t stride){
        return valid(source)&&valid(format)&&stride&&stride%4==0;
    }
    Port declare(std::string_view source,std::string_view format,uint32_t stride,bool allowUnpublished=false){
        if(!compatible(source,format,stride)||names_.size()>=UINT32_MAX)
            throw std::invalid_argument("Invalid publication declaration");
        for(const auto& def:names_)if(source==def.source)
            throw std::invalid_argument("Duplicate publication "+std::string(source));
        const auto index=uint32_t(names_.size());
        names_.push_back({std::string(source),std::string(format)});
        try{entries_.push_back({stride,allowUnpublished,{}});}
        catch(...){names_.pop_back();throw;}
        return Port(owner_,index);
    }
    Port resolve(std::string_view source,std::string_view format,std::optional<uint32_t> stride={})const{
        for(uint32_t i=0;i<names_.size();++i)if(names_[i].source==source){
            if(names_[i].format!=format)throw std::invalid_argument("Wrong record format for "+std::string(source));
            if(stride&&*stride!=entries_[i].stride)
                throw std::invalid_argument("Wrong record stride for "+std::string(source));
            return Port(owner_,i);
        }
        throw std::invalid_argument("Unknown publication "+std::string(source));
    }
    void publish(const Graph& graph,Port port,Publication value){
        Entry& slot=entries_[checked(port)];
        const auto& resource=graph.resource(value.id);
        const auto& buffer=resource.buffer;
        const auto rows=value.rows;
        // A declared host stream may have no first sample yet. It still
        // belongs to a real world. An absent producer cannot fabricate a
        // device version or expose data through this zero-row sentinel.
        const auto v=value.version;
        const bool empty=slot.allowUnpublished&&resource.owner==Owner::Upload&&v.world&&v.generation&&!v.sequence&&!v.revision&&
            !rows.count&&!rows.firstByte&&value.statusByte==UINT32_MAX&&!value.lowerSequence&&!value.displayVersion;
        if((!value.version&&!empty) || !buffer.handle || buffer.bytes<4 || buffer.bytes>UINT32_MAX ||
           !(buffer.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
           rows.firstByte%4 || rows.strideBytes!=slot.stride || !rows.fits(buffer.bytes) ||
           (value.statusByte!=UINT32_MAX && (value.statusByte%4 || uint64_t(value.statusByte)+4>rows.firstByte)))
            throw std::invalid_argument("Invalid publication layout or range");
        if(value.lowerSequence && (!value.version.revision || value.lowerSequence>=value.version.sequence))
            throw std::invalid_argument("Invalid derived publication");
        if(resource.owner==Owner::External){
            const auto& p=resource.producer;
            if(value.version!=resources::Version{p.origin,p.generation,p.version})
                throw std::invalid_argument("Mismatched external publication");
        }
        if(slot.value.id.epoch==value.id.epoch)throw std::logic_error("Publication already bound in this recording");
        slot.value=value;
    }
    const Publication& read(const Graph& graph,Port port)const{
        const auto& value=entries_[checked(port)].value;
        if(!value.id || value.id.epoch!=graph.generation())
            throw std::logic_error("Missing or stale publication");
        return value;
    }
private:
    static bool valid(std::string_view name){
        auto alpha=[](char c){return ('a'<=c&&c<='z')||('A'<=c&&c<='Z');};
        if(name.empty()||name.size()>96||!alpha(name.front()))return false;
        for(char c:name)if(!alpha(c)&&!('0'<=c&&c<='9')&&c!='.'&&c!='-'&&c!='_')return false;
        return true;
    }
    uint32_t checked(Port port)const{
        if(port.owner_!=owner_||port.index_>=entries_.size())throw std::invalid_argument("Foreign publication port");
        return port.index_;
    }
    // Allocated once on cold catalogue construction. A later scene may
    // reuse the same C++ address and port number after a reload.
    inline static std::atomic_uint64_t next_{};
    const uint64_t owner_=next_.fetch_add(1,std::memory_order_relaxed)+1;
    struct Name {std::string source,format;};
    struct Entry {uint32_t stride;bool allowUnpublished;Publication value;};
    std::vector<Name> names_;
    std::vector<Entry> entries_;
};
} // namespace studio::gpu
