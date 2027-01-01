#include "Candidate.hpp"
#include "bridge/compute/Asset.hpp"
#include "runtime/jobs/Background.hpp"
#include <chrono>
#include <map>

namespace studio::entities {

std::unique_ptr<Candidate> Candidate::build(const fs::path& ir,const Program& program,
                                           const ImportContext& source,std::stop_token stop,const Sequence* playback) {
    const auto begin=std::chrono::steady_clock::now();
    auto check=[&]{if(stop.stop_requested())throw jobs::Cancelled();};
    check();
    auto next=std::make_unique<Candidate>();
    std::map<fs::path,fs::path> resolved;
    auto resolve=[&](const fs::path& file) {
        check();
        if(file.is_absolute())return file;
        if(auto seen=resolved.find(file);seen!=resolved.end())return seen->second;
        for(const auto& dir:{ir.parent_path(),ir.parent_path().parent_path(),source.app,source.working}) {
            auto path=dir/file;
            if(fs::is_regular_file(path)) {
                resolved.emplace(file,path);
                return path;
            }
        }
        throw std::runtime_error("Character not found: "+pathText(file));
    };
    auto acquire=[&](const Model& model) {
        check();
        if(source.assets)for(const auto& item:source.assets->models)if(*item.model==model&&Character::dependencies(item.imported).matches()) {
            ++next->reused;
            return Character::instantiate(item.imported);
        }
        Character actor;
        actor.load(model.path,model.options);
        check();
        ++next->loaded;
        return actor;
    };

    // All mutable instances and animation identities belong exclusively to
    // this candidate. Active playback can evaluate the same imports in parallel.
    auto lead=source.avatar.empty()?utf8Path(Animation::asset(program.skeletonInput()).value_or("assets/characters/studio.glb")):source.avatar;
    const auto variant=Model::describe(resolve(lead),Animation::importOptions(program.skeletonInput()));
    next->actor=acquire(variant);
    next->graph.compile(program.skeletonInput(),program.declaredDuration(),next->actor,resolve);
    check();
    program.init(next->initial);
    next->objects=std::make_unique<Scene>(next->initial.scene.world);
    next->cast.compile(program,next->actor,variant,resolve,*next->objects,acquire);
    next->cast.selectArmCaches(next->actor);
    if(const auto& compute=next->initial.graph.compute;compute&&compute->plan().palette){
        const auto& actors=compute->plan().palette->actors;
        ensure(actors.size()==next->cast.members.size(),"Skin palette needs a segment for each actor");
        for(size_t i=0;i<actors.size();++i){
            const auto& a=actors[i];
            const auto& member=*next->cast.members[i].character;
            ensure(a.actor==next->cast.names[i]&&a.joints==member.skinMatrices().size(),
                   "Skin palette does not match actor "+std::to_string(i));
            if(!a.anchors)continue;
            std::vector<bool> used(a.joints);
            for(const auto& v:*a.anchors){
                ensure(v.index<a.joints&&!used[v.index]&&v.pivot.size()==3,"Invalid skin anchor");
                used[v.index]=true;
                const auto slot=Animation::skinSlot(member,v.index);
                ensure(slot.name==v.name,"Skin slot identity changed on "+a.actor);
                for(int k=0;k<3;++k)ensure(std::abs(slot.pivot[k]-v.pivot[k])<=1e-5f,"Skin pivot changed on "+a.actor);
            }
        }
    }
    if(program.behaviors()){
        std::optional<Sequence> local;
        if(!playback)playback=&local.emplace(Sequence::read(program));
        next->behaviors=Behaviors::compile(program,*playback,*next->objects,next->initial);
    }
    check();

    auto assets=std::make_shared<ImportContext::Catalog>();
    assets->program=program.snapshot();
    for(std::uint32_t slot=0;slot<next->cast.members.size();++slot) {
        auto handle=next->objects->performer(slot);
        const auto& member=next->cast.members[slot];
        auto imported=member.character->imported();
        next->objects->attach(handle,imported);
        if(slot==member.source) {
            auto model=next->objects->model(handle);
            assets->files.add(model->path,model->mesh);
            assets->files.add(Character::dependencies(imported));
            if(model->options.loadExpressionProfile) {
                auto profile=model->path;
                profile.replace_extension(".face.json");
                assets->files.add(profile,model->expressions);
            }
            assets->models.push_back({std::move(model),std::move(imported)});
        }
    }
    next->graph.dependencies(assets->files);
    for(const auto& role:next->cast.roles)role.animation.dependencies(assets->files);
    if(next->producer!=source.owner&&source.inspectPackage){
        next->checkedPackage=source.inspectPackage(ir,program);
        check();
    }
    ensure(!assets->files.poll(),"Asset changed while preparing this scene");
    next->assets=std::move(assets);
    next->objects->handover(source.owner);
    next->milliseconds=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
    return next;
}

bool Candidate::sameUploads(const Cast& active) const {
    if(cast.members.size()!=active.members.size())return false;
    for(std::size_t i=0;i<cast.members.size();++i) {
        const auto& a=cast.members[i];
        const auto& b=active.members[i];
        if(a.source!=b.source||!a.character->sharesAsset(*b.character))return false;
    }
    return true;
}

} // namespace studio::entities
