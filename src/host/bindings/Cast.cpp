#include "Stream.hpp"
#include "assets/Inputs.hpp"
#include "bridge/scene/CharacterSource.hpp"
#include "character/Animation.hpp"
#include <algorithm>
#include <map>

namespace studio::host::bindings {
namespace {
class Characters final:public Stream {
    struct Actor {
        Character body;
        Animation animation;
        CharacterImportOptions options;
        CharacterPose pose;
    };
    const render::Plan plan;
    const std::string prefix;
    double duration;
    std::vector<Actor> actors;
    std::vector<CastMember> members;
    std::vector<size_t> slots;
    std::optional<bridge::CharacterSource> source;
    bridge::MotionProviders providers;
    Costs::Replacements changes;
    bool installed{};
public:
    Characters(Registry& r,const wire::RendererCast& spec,const wire::RendererBindings& host)
        :plan(r.plan(spec.unit)),prefix(spec.prefix),duration(spec.duration),slots(plan.description().resources.size(),SIZE_MAX){
        std::map<std::filesystem::path,uint32_t> imports;
        assets::WatchList dependencies;
        auto resolve=[&](const std::filesystem::path& path){return r.asset(path);};
        actors.reserve(spec.actors.size());
        members.reserve(spec.actors.size());
        for(const auto& entry:spec.actors){
            auto& actor=actors.emplace_back();
            auto asset=Animation::asset(&entry.skeleton);
            actor.options=Animation::importOptions(&entry.skeleton);
            uint32_t index=uint32_t(members.size());
            if(entry.instanceOf){
                ensure(!asset&&*entry.instanceOf<index,"Expected an earlier Renderer actor without a new asset");
                index=members[*entry.instanceOf].source;
            }else{
                ensure(asset.has_value(),"Missing Renderer actor asset");
                auto file=resolve(utf8Path(*asset));
                auto [it,fresh]=imports.try_emplace(file,index);
                if(fresh){
                    actor.body.load(file,actor.options);
                    dependencies.add(Character::dependencies(actor.body.imported()));
                }
                else index=it->second;
            }
            if(index<members.size()){
                auto& original=actors[index];
                ensure(actor.options==original.options,"Incompatible options for a shared actor mesh");
                actor.body=Character::instantiate(original.body.imported());
            }
            actor.animation.compile(&entry.skeleton,duration,actor.body,resolve);
            actor.animation.dependencies(dependencies);
            actor.pose.height=entry.height;
            actor.pose.yaw=entry.yaw;
            if(auto& v=entry.feet)actor.pose.feet={(*v)[0],(*v)[1],(*v)[2]};
            members.push_back({&actor.body,index});
        }
        for(auto& file:dependencies.paths())r.sources.dependencies.push_back(std::move(file));
        auto delegated=[&](const char* name,uint32_t stride,std::string_view layout){
            const auto port=prefix+"."+name;
            const auto full=spec.unit+"/"+port;
            auto matches=[&](const auto& link){return link.unit==spec.unit&&link.port==port;};
            // Internal buffers and links have no source to register here.
            const auto available=r.program.sources();
            bool supplied=std::ranges::find(available,full)==available.end();
            auto take=[&](bool valid){
                ensure(!supplied&&valid,"Incompatible character provider "+full);
                supplied=true;
            };
            if(host.tables)for(const auto& t:*host.tables)if(matches(t))take(t.stride==stride);
            if(host.runtime)for(const auto& c:host.runtime->columns)if(matches(c))
                take(!c.countPort&&c.layout==layout&&c.stride==stride);
            return supplied;
        };
        providers={delegated("jointWorld",sizeof(glm::mat4),jointsLayout),
                   delegated("shapeWeights",sizeof(float),weightsLayout)};
        for(auto port:bridge::characterPorts(plan,prefix,members,providers))
            slots.at(port)=r.slot(spec.unit,plan.description().resources.at(port).name);
    }
    void activate(Device& d)override{source.emplace(d,plan,prefix,members,3,nullptr,providers);}
    void replace(Device& d,const Stream& prior)override{
        const auto& old=dynamic_cast<const Characters&>(prior);
        source.emplace(d,plan,prefix,members,3,&old.source.value(),providers);
        changes=old.changes;
        auto receipt=source->costs();
        ++changes.installs;
        changes.samples+=old.source->costs().frames;
        changes.geometry+=receipt.staticBytes;
        changes.maps+=receipt.textureBytes;
        changes.sharedGeometry+=receipt.retainedStaticBytes;
        changes.sharedMaps+=receipt.retainedTextureBytes;
    }
    void publish(Frame out,const render::Sample& sample,const StereoView*)override{
        if(source->needsAnimation())for(auto& actor:actors){
            actor.pose.time=float(std::min(duration,sample.seconds));
            actor.animation.update(actor.body,actor.pose);
        }
        auto page=source->motion(members,sample.sequence);
        if(!page)throw std::runtime_error("No free animation page "+prefix);
        if(!installed){
            for(const auto& item:source->fixed()){
                auto slot=slots.at(item.port);
                ensure(slot<out.size(),"Animation published an undeclared port");
                out[slot].input=item;
            }
            installed=true;
        }
        for(auto& item:page->inputs()){
            auto slot=slots.at(item.port);
            ensure(slot<out.size(),"Animation published an undeclared port");
            out[slot].input=std::move(item);
        }
    }
    void measure(Costs& c)const override{
        auto a=source->costs();
        c.casts.add(changes);
        c.casts.samples+=a.frames;
        c.actorSamples+=a.frames;c.geometryBytes+=a.staticBytes;c.mapBytes+=a.textureBytes;
        c.paletteBytes+=a.paletteBytes;c.morphBytes+=a.weightBytes;c.uniformBytes+=a.uniformBytes;
    }
};
}
Reader cast(Registry& r,const wire::RendererCast& spec,const wire::RendererBindings& host){
    return std::make_unique<Characters>(r,spec,host);
}
} // namespace studio::host::bindings
