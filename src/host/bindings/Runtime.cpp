#include "Stream.hpp"
#include "bridge/Records.hpp"
#include "contracts/generated/RuntimeIRJson.hpp"
#include "core/Document.hpp"
#include <map>
#include <set>

namespace studio::host::bindings {
namespace {
class Columns final:public RuntimeRows {
    struct Output {
        render::Plan plan;
        wire::RendererColumn spec;
        size_t rows{},length{};
        std::unique_ptr<bridge::Records> table;
    };
    struct Edit {
        uint32_t tick;
        runtime::Column column;
        entities::Handle owner;
        std::vector<uint32_t> words;
    };
    struct Pending {
        wire::RuntimeIR program;
        std::optional<std::vector<wire::RendererRowEdit>> edits;
    };
    std::optional<runtime::Host> running;
    std::unique_ptr<Pending> pending;
    uint32_t hz{};
    std::vector<Output> outputs;
    std::vector<Edit> edits;
    size_t next{};
    uint64_t tick{};
public:
    Columns(Registry& r,wire::RendererRuntime source){
        auto file=r.asset(utf8Path(source.program));
        auto program=core::Document::read(file).root().get<wire::RuntimeIR>();
        // A file cannot select a native library. A trusted binding can supply
        // its own Host with an explicit module allowlist instead.
        ensure(program.modules.empty(),"Runtime modules require a native Renderer source");
        hz=program.fixedHz;
        for(auto& spec:source.columns){
            auto& plan=r.plan(spec.unit);
            const auto rows=r.slot(spec.unit,spec.port);
            const auto length=spec.countPort?r.slot(spec.unit,*spec.countPort):SIZE_MAX;
            outputs.push_back({plan,std::move(spec),rows,length});
        }
        pending=std::make_unique<Pending>(Pending{std::move(program),std::move(source.edits)});
        if(!r.schedule.background)install();
    }
    runtime::Host& host()override{return running.value();}
    void install(){
        auto& world=running.emplace();
        world.install(pending->program);
        using Id=std::pair<uint64_t,uint64_t>;
        struct State {
            runtime::Column key;
            uint32_t stride,capacity;
            bool dense;
            std::set<Id> owners;
            std::map<Id,uint32_t> last;
        };
        std::map<std::string,State> columns;
        for(auto& output:outputs){
            auto& spec=output.spec;
            const auto n=render::Table::recordCapacity(output.plan,spec.port,spec.stride,spec.countPort.value_or(""));
            auto key=world.column(spec.column,spec.layout,spec.stride,n);
            const bool dense=spec.layout==jointsLayout||spec.layout==weightsLayout;
            auto [it,fresh]=columns.try_emplace(spec.column,State{key,spec.stride,n,dense});
            if(fresh)for(auto owner:world.owners(key))it->second.owners.emplace(owner.world,owner.key);
            ensure(!dense||it->second.owners.size()==n,"Incomplete character column "+spec.column);
        }
        if(pending->edits)for(auto& edit:*pending->edits){
            auto found=columns.find(edit.column);
            ensure(found!=columns.end(),"Edit requires a bound column "+edit.column);
            auto& column=found->second;
            auto owner=world.entity(edit.space,edit.owner);
            ensure(world.alive(owner),"Unknown edit owner "+edit.owner);
            const Id id{owner.world,owner.key};
            ensure((edits.empty()||edits.back().tick<=edit.tick)&&column.last[id]<edit.tick,
                   "Unordered or duplicate Runtime row edit");
            column.last[id]=edit.tick;
            if(edit.words){
                ensure(edit.words->size()*4==column.stride,"Wrong edited row size "+edit.column);
                column.owners.insert(id);
                ensure(column.owners.size()<=column.capacity,"Runtime edit exceeds capacity "+edit.column);
            }else{
                ensure(!column.dense,"Cannot remove an indexed character row "+edit.column);
                ensure(column.owners.erase(id)!=0,"Removing a missing row "+edit.column);
            }
            edits.push_back({edit.tick,column.key,owner,edit.words?std::move(*edit.words):std::vector<uint32_t>{}});
        }
        pending.reset();
    }
    void activate(Device& d)override{
        if(pending)install();
        for(auto& output:outputs){
            const auto& c=output.spec;
            output.table=std::make_unique<bridge::Records>(d,output.plan,c.port,*running,c.column,c.layout,c.stride,
                                                           3,c.countPort.value_or(""));
        }
    }
    void publish(Frame out,const render::Sample& sample,const StereoView*)override{
        auto& world=*running;
        const auto due=tickAt(sample.seconds,hz);
        while(tick<due){
            ++tick;
            while(next<edits.size()&&edits[next].tick==tick){
                auto& e=edits[next++];
                if(e.words.empty())ensure(world.remove(e.column,e.owner),"Missing edited row");
                else world.put(e.column,e.owner,std::as_bytes(std::span(e.words)));
            }
            world.step();
        }
        for(auto& output:outputs){
            auto page=output.table->sample(world);
            if(!page)throw std::runtime_error("No free ECS page "+output.spec.port);
            out[output.rows].input=std::move(page->records);
            if(output.length!=SIZE_MAX)out[output.length].input=std::move(page->length.value());
        }
    }
    void measure(Costs& c)const override{
        c.ticks+=tick;
        for(auto& output:outputs)c.columns.add(output.table->costs());
    }
};
}
RuntimeReader runtimeRows(Registry& r,wire::RendererRuntime spec){return std::make_unique<Columns>(r,std::move(spec));}
} // namespace studio::host::bindings
