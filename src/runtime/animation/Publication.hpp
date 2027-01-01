#pragma once
#include "character/Character.hpp"
#include "core/ResourceView.hpp"
#include <atomic>
#include <span>
#include <stdexcept>
#include <vector>

namespace studio::animation {

// One immutable mesh source can back several independent pose segments.
// Offsets and lengths are in elements of their respective streams.
struct Layout {
    struct Pose {
        uint32_t palette{},weights{},matrices{},morphs{},source{};
        const CharacterVertex* rest{}; // Immutable asset retained by the installed skin.
    };
    std::vector<Pose> poses;
    uint32_t joints{},morphs{},channels{};
    bool sleeves{};

    void reserve(size_t actors){
        poses.reserve(actors);
        palette_.reserve(actors);
        shapes_.reserve(actors);
    }
private:
    friend class Publisher;
    // Storage is allocated with the candidate. Live spans exist only while
    // the synchronous consumer is borrowing the completed rig output.
    std::vector<resources::Segment<glm::mat4>> palette_;
    std::vector<resources::Segment<float>> shapes_;
};

struct Sample {
    resources::HostView<glm::mat4> palette;
    resources::HostView<float> morphs;
    uint64_t displayVersion{};
    bool sleeves{};
};

// A frame slot retains only the committed metadata, never actor references.
struct Receipt {
    resources::Version version{};
    resources::Rows palette{},morphs{};
    uint64_t displayVersion{},weightBytes{};
    uint32_t flags{};
    uint64_t paletteAllocation{},weightAllocation{};
};

class Publisher final {
    static uint64_t identity()noexcept{
        static std::atomic_uint64_t next{};
        return next.fetch_add(1,std::memory_order_relaxed)+1;
    }
    resources::Version stamp_{identity()};
    const Layout* active_{};
public:
    Publisher()=default;
    Publisher(const Publisher&)=delete;
    Publisher& operator=(const Publisher&)=delete;
    void installed(const Layout& layout)noexcept{
        active_=&layout;
        ++stamp_.generation;
    }

    // The frame owner calls this after the last constraint and gaze edit.
    // Complete the host task before returning ownership of the actor arrays.
    template<class Member,class Task>
    Receipt publish(Layout& layout,std::span<const Member> actors,uint64_t display,Task&& transfer){
        if(active_!=&layout||actors.empty()||actors.size()!=layout.poses.size())
            throw std::invalid_argument("Unbound animation layout");
        auto& palette=layout.palette_;
        auto& shapes=layout.shapes_;
        if(!palette.empty()||!shapes.empty()||
           actors.size()>palette.capacity()||actors.size()>shapes.capacity())
            throw std::logic_error("Animation layout busy or unprepared");
        struct Release {
            std::vector<resources::Segment<glm::mat4>>& matrices;
            std::vector<resources::Segment<float>>& values;
            ~Release(){matrices.clear();values.clear();}
        } release{palette,shapes};
        bool sleeves=false;
        for(size_t i=0;i<actors.size();++i){
            const auto& p=layout.poses[i];
            const auto* actor=actors[i].character;
            if(!actor||actors[i].source!=p.source||actor->vertices().data()!=p.rest)
                throw std::invalid_argument("Character does not match the installed mesh");
            const auto& matrices=actor->skinMatrices();
            if(matrices.size()!=p.matrices)throw std::invalid_argument("Palette changed without reload");
            palette.push_back({p.palette,matrices});
            if(p.morphs){
                const auto& values=actor->morphWeights();
                if(values.size()!=p.morphs)throw std::invalid_argument("Shape count changed without reload");
                shapes.push_back({p.weights,values});
            }
            if(layout.sleeves&&!sleeves){
                auto v=actor->sleeveBlend();
                sleeves=v.x>0||v.y>0;
            }
        }
        auto next=stamp_;
        if(!++next.sequence||!next)throw std::overflow_error("Animation publication exhausted");
        const Sample sample{{next,layout.joints,palette},{next,layout.morphs,shapes},display,sleeves};
        // Sleeve controls are scalar getters. Write them into the final
        // destination only if the current pose actually needs the extension.
        const auto writeSleeves=[actors](std::span<float> output){
            if(output.size()!=actors.size()*2)throw std::invalid_argument("Invalid sleeve range");
            for(size_t i=0;i<actors.size();++i){
                const auto pair=actors[i].character->sleeveBlend();
                output[2*i]=pair.x;
                output[2*i+1]=pair.y;
            }
        };
        auto result=transfer(sample,writeSleeves);
        stamp_=next;
        return result;
    }
};
} // namespace studio::animation
