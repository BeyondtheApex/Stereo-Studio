#pragma once
#include "Sequence.hpp"
#include "entities/Handle.hpp"
#include <algorithm>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace studio {
namespace entities {class Scene;}

// Registered on anchored entities at admission. Bindings store only local
// indices. A registry reset revokes the world token while retaining the
// layout and all the immutable property mappings.
struct PropertyReceiver {uint32_t lane{};};
struct CaptureReceiver {bool available{true};};

class Behaviors final {
    struct Rule {
        uint32_t begin{},end{};
        std::optional<uint32_t> marker;
        std::optional<Owner> owner;
        std::optional<bool> left,cancelled;
        double from{},until{};
        bool matches(const Event&)const noexcept;
    };
    struct Action {
        wire::BehaviorOp op{};
        uint32_t lane{},index{};
        glm::vec4 value{};
    };
    std::array<std::vector<Rule>,std::size(eventNames)> rules;
    std::vector<Action> actions;
    std::vector<std::vector<PropertyOverride>> lanes;
    uint64_t world{},epoch{},lastSequence{};
    uint32_t markerCount{};
    double start{};
    bool shutter{},needsHost{},controlsRoles{};
    Behaviors()=default;
public:
    using Result=wire::BehaviorResult;
    struct Receipt {
        Result status{};
        uint64_t sequence{},tick{};
        uint32_t applied{};
        uint64_t firstInputTick{};
    };
    struct Status {
        Receipt last;
        uint64_t received{},applied{},rejected{},ignored{};
    } status;

    // A display sees only numeric property cells. Rules, commands, registry
    // tokens and execution cursors always remain in the simulation world.
    class View {
        friend class Behaviors;
        std::vector<std::vector<PropertyOverride>> lanes;
        uint64_t epoch{},revision{};
        void copy(const std::vector<std::vector<PropertyOverride>>& source,
                  uint64_t generation,uint64_t applied) noexcept {
            if(epoch==generation&&revision==applied)return;
            for(size_t i=0;i<lanes.size();++i)if(!lanes[i].empty())
                std::copy(source[i].begin(),source[i].end(),lanes[i].begin());
            epoch=generation;
            revision=applied;
        }
    public:
        explicit operator bool()const noexcept {return !lanes.empty();}
        Overrides edits(uint32_t lane=0)const noexcept {return lanes.empty()?Overrides{}:Overrides(lanes[lane]);}
        void accept(const View& v)noexcept{copy(v.lanes,v.epoch,v.revision);}
    };
    View makeView()const {
        View v;
        v.lanes=lanes;
        v.epoch=epoch;
        v.revision=status.applied;
        return v;
    }
    void publish(View& view)const noexcept {view.copy(lanes,epoch,status.applied);}

    // After joining a cancelled writer, shed its unpublished edits and
    // continue the authored timeline at the last committed serial.
    void restore(const View& view,const Status& committed)noexcept{
        for(size_t i=0;i<lanes.size();++i)
            std::copy(view.lanes[i].begin(),view.lanes[i].end(),lanes[i].begin());
        status=committed;
        lastSequence=committed.last.sequence;
        shutter=false;
    }

    static std::unique_ptr<Behaviors> compile(const Program&,const Sequence&,entities::Scene&,const Evaluation&);
    void reset(uint64_t token,uint64_t activeEpoch,double seek=0) noexcept;
    Receipt receive(uint64_t token,uint64_t sequence,const Event&) noexcept;
    Receipt observe(uint64_t sequence,const Event& e) noexcept {return receive(world,sequence,e);}
    bool capture() noexcept {return std::exchange(shutter,false);}
    bool requiresHost()const noexcept {return needsHost;}
    bool affectsRoles()const noexcept {return controlsRoles;}
    Overrides edits(uint32_t lane=0)const noexcept {return lanes[lane];}
};
} // namespace studio
