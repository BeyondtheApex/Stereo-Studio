#pragma once
#include "gpu/graph/Resources.hpp"
#include "Asset.hpp"
#include "gpu/graph/Publications.hpp"

namespace studio::gpu::outputs { struct Plan; }
namespace studio::gpu::compute {
// The graph, queue and submission points belong to the caller. There is one
// execution path for offscreen work and nodes in a larger render graph.
class Execution final {
    friend class FrozenGeometry;
    struct State;
    std::unique_ptr<State> state;
    Resources& begin(Graph&,uint32_t);
public:
    Execution(Device&,const Asset&,uint32_t slots,const Publications* catalog=nullptr);
    std::span<const Publications::Port> ports()const noexcept;
    ~Execution();
    Execution(const Execution&)=delete;
    Execution& operator=(const Execution&)=delete;
    // Output plans may change independently of persistent compute resources.
    // The renderer owns each resolved set and fills in only current graph ids.
    struct Projection {
        uint32_t batch{};
        Binding matrix{};
    };
    std::vector<Projection> projections(const outputs::Plan&)const;
    void add(Graph&,uint32_t slot,bool requestReadback,const Publications* inputs=nullptr,
             std::span<const Projection> views={});
    // All imported records use the same pin, retirement and rollback
    // protocol as authored buffers. The binder is synchronous and inlined.
    template<class Binder> void add(Graph& g,uint32_t slot,bool capture,const Publications* inputs,
                                    std::span<const Projection> views,Binder&& bind){
        auto& pool=begin(g,slot);
        try{bind(pool);}
        catch(...){cancel();throw;}
        append(g,slot,capture,inputs,views);
    }
    // Resolve all slots and validate the declared graphics reads without
    // submitting commands or advancing any persistent state.
    void prepare(Device&);
    // A fixed slot allocation is resolved once at prepare(). IDs for the
    // same range are recording-local and valid only after add().
    std::span<const VkDescriptorBufferInfo> paletteSlots()const noexcept;
    Binding palette(uint32_t slot)const;
    // Owner thread, between recordings. Return false for structural changes.
    bool constants(const Asset& previous,const Asset& next);
    void graphics(uint32_t slot,std::vector<Binding>& uses)const;
    uint32_t draw(VkCommandBuffer,uint32_t slot)const;
    void submitted(TimelinePoint);
    bool retire(uint32_t slot);
    void cancel();
    std::span<const std::byte> result(uint32_t slot,uint32_t index) const;
    const ResourceStats& stats()const noexcept;
private:
    void append(Graph&,uint32_t,bool,const Publications*,std::span<const Projection>);
};

// One coherent geometry version, owned by the downstream consumer. Its
// resources travel with that consumer's submission and retirement.
class FrozenGeometry final {
    struct Data;
    std::unique_ptr<Data> data;
public:
    FrozenGeometry(const Device&,Resources&,const Execution&);
    ~FrozenGeometry();
    VkDeviceSize storageBytes()const noexcept;
    VkDeviceSize copyBytes()const noexcept;
    void capture(Graph&,Resources&,const Execution&,uint32_t slot);
    void graphics(Resources&,std::vector<Binding>&)const;
    uint32_t draw(VkCommandBuffer)const;
};
}
