#pragma once
#include "runtime/Jobs.hpp"
#include "runtime/jobs/Schedule.hpp"
#include <array>

namespace studio::photo {

// Private to one writer. Blocking sinks never occupy the playback pool.
// The writer participates and owns all final publication and slot release.
class EncodeWorkers {
public:
    using Action=std::move_only_function<void(uint32_t)>;
    static constexpr uint32_t scratchSlots=3;
    static constexpr uint32_t batchLimit=48;
    struct Totals {
        uint64_t compiled{},dispatches{},tasks{};
        uint32_t workers{};
    };
private:
    struct Batch {
        Action encode,commit,side;
        uint32_t first{};
        void produce(uint32_t i){encode(first+i);}
        void consume(uint32_t i){commit(first+i);}
        void independent(uint32_t i){side(i);}
    };
    struct Shape {
        uint32_t blocks{},outputs{};
        bool operator==(const Shape&)const=default;
    };
    using Plan=jobs::Schedule<Batch>;
    struct Cached {
        Shape shape;
        std::unique_ptr<Plan> plan;
    };
    // Independent streams, full batches, remainder. Varying resolutions
    // cannot grow the cache. Jobs are initialized lazily on the writer.
    std::array<Cached,3> cache{};
    std::optional<Jobs> pool;
    uint32_t limit;
    Totals totals{};

    static std::unique_ptr<Plan> compile(Shape shape){
        using namespace jobs;
        auto plan=std::make_unique<Plan>();
        for(uint32_t i=0;i<shape.outputs;++i){
            auto name="stream."+std::to_string(i);
            plan->task<&Batch::independent>({name,{},{"done."+name},{write(name)},
                i+1==shape.outputs?Affinity::Owner:Affinity::Any},i);
        }
        for(uint32_t i=0;i<shape.blocks;++i){
            auto key=std::to_string(i),slot="slot."+std::to_string(i%scratchSlots);
            Task fill{"fill."+key,{},{"ready."+key},{write(slot)}};
            if(i>=scratchSlots)fill.inputs.push_back("written."+std::to_string(i-scratchSlots));
            Task writeBlock{"write."+key,{"ready."+key},{"written."+key},{read(slot),write("file")}};
            if(i)writeBlock.inputs.push_back("written."+std::to_string(i-1));
            plan->task<&Batch::produce>(std::move(fill),i);
            plan->task<&Batch::consume>(std::move(writeBlock),i);
        }
        plan->compile();
        return plan;
    }
    void dispatch(Shape shape,Batch& batch){
        const auto concurrency=shape.outputs+std::min(shape.blocks,scratchSlots);
        const auto extra=std::min(limit,concurrency-1);
        if(!pool||pool->count()<extra)pool.emplace(int(extra));
        auto& slot=cache[!shape.blocks?0:shape.blocks==batchLimit?1:2];
        if(!slot.plan||slot.shape!=shape){
            slot.plan=compile(shape);
            slot.shape=shape;
            ++totals.compiled;
        }
        ++totals.dispatches;
        totals.workers=pool->count();
        totals.tasks+=slot.plan->tasks().size();
        slot.plan->run(*pool,batch);
    }
public:
    explicit EncodeWorkers(uint32_t maxWorkers=scratchSlots):limit(std::min(maxWorkers,scratchSlots)){}
    const Totals& stats()const{return totals;}

    void outputs(uint32_t count,Action encode){
        if(!count||count>scratchSlots+1||!encode)throw std::invalid_argument("Invalid independent outputs");
        Batch batch{{},{},std::move(encode)};
        dispatch({0,count},batch);
    }
    // At most scratchSlots groups may be prepared ahead. No worker waits
    // for a future task. A failed preparation blocks every dependent write.
    void ordered(uint32_t count,Action fill,Action write,Action other={}){
        if(!count||!fill||!write)throw std::invalid_argument("Invalid ordered outputs");
        Batch batch{std::move(fill),std::move(write),std::move(other)};
        while(batch.first<count){
            const auto size=std::min(count-batch.first,batchLimit);
            dispatch({size,uint32_t(batch.first==0&&bool(batch.side))},batch);
            batch.first+=size;
        }
    }
};
} // namespace studio::photo
