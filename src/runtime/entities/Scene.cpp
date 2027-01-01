#include "Scene.hpp"
#include "Registry.hpp"
#include "runtime/World.hpp"
#include <limits>

namespace studio::entities {
namespace {
using Key=std::uint64_t;
constexpr Key missing=std::numeric_limits<Key>::max();
constexpr std::string_view actors="actor",objects="object";

void require(bool ok,const char* message) {
    if(!ok)throw std::invalid_argument(message);
}
}

Model Model::describe(const std::filesystem::path& path,CharacterImportOptions options) {
    auto mesh=assets::inspect(path);
    require(mesh.has_value(),"Missing model");
    Model result{path,options,*mesh,{}};
    if(options.loadExpressionProfile) {
        auto profile=path;
        profile.replace_extension(".face.json");
        result.expressions=assets::inspect(profile);
    }
    return result;
}

struct Scene::Data {
    // Mutable registry internals never leak through the public lane queries.
    struct Body { BodyBinding value; };
    struct Draw { DrawBinding value; };
    struct Actor { ActorBinding value; };
    Registry db;
    Key stage{};
    std::vector<Key> ids,poses,cast;
    bool sealed{};

    // The first matching source owns the immutable variant. Additional
    // performers alias it regardless of EnTT's storage iteration order.
    template<class Match> auto source(Match&& matches) {
        db.checkThread();
        require(!sealed,"Rebuild the scene to change actor bindings");
        auto index=std::uint32_t(cast.size());
        std::shared_ptr<const Model> found;
        db.each<const Actor>([&](Handle h,const Actor& row) {
            if(row.value.slot!=row.value.source||row.value.slot>=index)return;
            auto existing=db.retain<Model>(h);
            if(matches(*existing)) {
                found=std::move(existing);
                index=row.value.slot;
            }
        });
        return std::pair{index,std::move(found)};
    }

    Handle address(Key key) const {
        if(key==missing)return {};
        return {db.world(),key}; // compiled entries are anchored for this layout
    }
    Handle at(const std::vector<Key>& keys,std::uint32_t slot) const {
        db.checkThread();
        return slot<keys.size()?address(keys[slot]):Handle{};
    }
};

Scene::Scene(std::shared_ptr<const World> layout):data(std::make_unique<Data>()) {
    require(bool(layout),"Scene requires a world");
    auto& db=data->db;
    auto scene=db.create("resource","world");
    db.attach<World>(scene,layout);
    db.anchor(scene);
    data->stage=scene.key;
    const auto& world=*layout;
    const auto& cfg=world.physics;
    const auto& list=world.instances;
    require((world.names.empty()&&list.empty())||
            (world.names.size()==list.size()+1&&world.names[0]=="$prop"),"Missing world labels");
    data->ids.assign(list.size()+1,missing);
    data->poses.assign(3,missing);
    auto create=[&](std::string_view name) {
        auto h=db.create(objects,name);
        db.anchor(h);
        return h;
    };
    auto bind=[&](Handle h,BodyBinding binding) {
        db.emplace<Data::Body>(h,binding);
        if(binding.id!=noBody)data->ids.at(binding.id)=h.key;
        if(binding.pose)data->poses.at(binding.pose)=h.key;
    };
    if(cfg.enableProp)bind(create("$prop"),{BodyBinding::Source::Prop,propBody,UINT32_MAX,1});
    if(cfg.enableHand)bind(create("$hand"),{BodyBinding::Source::Hand,noBody,UINT32_MAX,2});
    std::uint32_t config=0;
    for(std::uint32_t i=0;i<list.size();++i) {
        const auto id=i+1;
        const auto& part=list[i];
        const auto& name=world.names[id];
        require(name!="$prop"&&name!="$hand","Reserved object label");
        auto entity=create(name);
        db.emplace<Data::Draw>(entity,DrawBinding{i,part.object,part.relative});
        if(config<cfg.bodies.size()&&cfg.bodies[config].id==id) {
            const auto& body=cfg.bodies[config];
            const auto pose=body.mass>0?std::uint32_t(data->poses.size()):0;
            require(!part.relative&&part.object==pose,"Solver and draw lanes disagree");
            if(pose)data->poses.push_back(missing);
            bind(entity,{BodyBinding::Source::Configured,id,config,pose});
            ++config;
        } else {
            require(part.relative?(part.object!=2&&bool(poseOwner(part.object))):part.object==0,
                    "Unbound visual parent");
        }
    }
    require(config==cfg.bodies.size(),"Missing or reordered solver binding");
    for(std::uint32_t i=0;i<world.drives.size();++i) {
        auto* b=db.get<Data::Body>(physical(world.drives[i].id));
        require(b&&b->value.pose&&b->value.drive==UINT32_MAX,"Invalid drive binding");
        b->value.drive=i;
    }
}

Scene::~Scene()=default;
void Scene::handover(std::thread::id to) {
    data->sealed=true;
    data->db.handover(to);
}
void Scene::attach(Handle h,Character::Imported asset) {
    auto participant=member(h);
    require(bool(participant),"Missing actor for imported model");
    if(participant->slot!=participant->source)
        require(imported(performer(participant->source))==asset,"Different assets in one model batch");
    data->db.attach<CharacterAsset>(h,std::move(asset));
}
Character::Imported Scene::imported(Handle h) const {
    return member(h)?data->db.retain<CharacterAsset>(h):nullptr;
}
Registry& Scene::registry(){return data->db;}
const Registry& Scene::registry() const {return data->db;}
void Scene::reset(){data->db.revoke();}
std::uint64_t Scene::world() const {return data->db.world();}
bool Scene::alive(Handle h) const {return data->db.alive(h);}
Handle Scene::stage() const {return data->address(data->stage);}
const World& Scene::layout() const {return *data->db.retain<World>(stage());}
Handle Scene::object(std::string_view name) const {
    auto h=data->db.find(objects,name);
    return data->db.has<Data::Body>(h)||data->db.has<Data::Draw>(h)?h:Handle{};
}
Handle Scene::physical(std::uint32_t solverId) const {return data->at(data->ids,solverId);}
Handle Scene::poseOwner(std::uint32_t slot) const {return data->at(data->poses,slot);}
std::optional<BodyBinding> Scene::body(Handle h) const {
    if(auto* row=data->db.get<Data::Body>(h))return row->value;
    return {};
}
std::optional<DrawBinding> Scene::draw(Handle h) const {
    if(auto* row=data->db.get<Data::Draw>(h))return row->value;
    return {};
}

Handle Scene::bindActor(std::string_view name,Model model) {
    auto [source,shared]=data->source([&](const Model& entry){return entry==model;});
    if(!shared)shared=std::make_shared<const Model>(std::move(model));
    return addActor(name,source,std::move(shared));
}

Handle Scene::bindActor(std::string_view name,const std::filesystem::path& path,CharacterImportOptions options) {
    // A single candidate freezes a model version on first use. A new
    // candidate always checks the files again before any cross-scene reuse.
    auto [source,shared]=data->source([&](const Model& entry){return entry.path==path&&entry.options==options;});
    if(!shared)shared=std::make_shared<const Model>(Model::describe(path,options));
    return addActor(name,source,std::move(shared));
}

Handle Scene::addActor(std::string_view name,std::uint32_t source,std::shared_ptr<const Model> shared) {
    auto& db=data->db;
    const auto slot=actorCount();
    auto id=db.create(actors,name);
    try {
        db.attach<Model>(id,std::move(shared));
        db.emplace<Data::Actor>(id,ActorBinding{slot,source});
        data->cast.push_back(id.key);
        db.anchor(id);
    } catch(...) {
        db.destroy(id);
        throw;
    }
    return id;
}
std::uint32_t Scene::actorCount() const {
    data->db.checkThread();
    return std::uint32_t(data->cast.size());
}
Handle Scene::actor(std::string_view name) const {
    auto h=data->db.find(actors,name);
    return data->db.has<Data::Actor>(h)?h:Handle{};
}
Handle Scene::performer(std::uint32_t slot) const {return data->at(data->cast,slot);}
std::optional<ActorBinding> Scene::member(Handle h) const {
    if(auto* row=data->db.get<Data::Actor>(h))return row->value;
    return {};
}
std::shared_ptr<const Model> Scene::model(Handle h) const {
    return member(h)?data->db.retain<Model>(h):nullptr;
}
} // namespace studio::entities
