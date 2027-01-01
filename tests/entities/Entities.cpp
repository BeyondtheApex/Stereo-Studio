#include "runtime/entities/Registry.hpp"
#include "runtime/entities/Scene.hpp"
#include "WorldInput.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <set>
#include <string>

namespace {
namespace fs=std::filesystem;
namespace ecs=studio::entities;
using Json=nlohmann::json;
void check(bool flag,const char* reason) {
    if(!flag)throw std::runtime_error(reason);
}
template<class F> void rejects(F&& fn,std::string_view message) {
    try{fn();}
    catch(const std::exception& ex) {
        check(std::string_view(ex.what()).contains(message),ex.what());
        return;
    }
    throw std::runtime_error("Expected rejection: "+std::string(message));
}

struct Motion { float speed; };
struct State { float value; };
struct Tag {};
struct Blob { int value; };

void components() {
    ecs::Registry first,second;
    auto a=first.create("runtime","same");
    auto b=second.create("runtime","same");
    auto other=first.create("sensors","same");
    check(a.key==b.key&&a.world!=b.world&&a!=other,"cross-world identity");
    check(first.find("sensors","same")==other&&first.find("runtime","same")==a,"scoped name");
    auto [space,name]=first.name(a);
    check(space=="runtime"&&name=="same","reverse name");
    rejects([&]{first.create("runtime","same");},"Duplicate entity");
    rejects([&]{first.create("","same");},"Invalid entity name");
    rejects([&]{first.create("runtime",std::string_view("x\0y",3));},"Invalid entity name");
    check(!first.destroy(b)&&!first.destroy({}),"wrong world accepted");
    check(!first.alive({a.world,UINT64_MAX}),"reserved id");
    rejects([&]{first.emplace<State>(b,0.f);},"stale");
    first.emplace<State>(a,1.f);
    first.emplace<State>(other,17.f);
    first.emplace<Motion>(a,2.f);
    first.emplace<Tag>(a);
    check(first.has<Tag>(a)&&!first.has<Tag>(b)&&!first.has<Tag>(other),"tag lookup");
    rejects([&]{first.emplace<State>(a,0.f);},"Duplicate component");
    int tagged=0;
    first.each<Tag>([&](ecs::Handle h,auto&&...){check(h==a,"wrong tagged record");++tagged;});
    check(tagged==1,"tag selection");
    int updates=0;
    first.each<State,const Motion>([&](ecs::Handle h,State& state,const Motion& motion){
        check(h==a,"wrong typed query");
        state.value+=motion.speed;
        ++updates;
        rejects([&]{first.destroy(a);},"during entity iteration");
    });
    check(updates==1&&first.get<State>(a)->value==3&&first.get<State>(other)->value==17,"batch state");
    rejects([&]{first.each<State>([](auto,auto&){throw std::runtime_error("stop");});},"stop");
    check(first.remove<Motion>(a)&&!first.remove<Motion>(a),"remove");
    auto fresh=std::async(std::launch::async,[&]{
        rejects([&]{first.create("scope","wrong");},"foreign thread");
        rejects([&]{first.find("sensors","same");},"foreign thread");
        rejects([&]{first.get<State>(a);},"foreign thread");
        ecs::Registry local;
        return local.create("runtime","same");
    });
    check(!first.alive(fresh.get()),"independent thread token");
    check(first.destroy(a)&&!first.alive(a)&&!first.get<State>(a)&&!first.find("runtime","same"),"destroy");
    auto previous=a;
    for(int i=0;i<8192;++i) {
        auto next=first.create("runtime","same");
        check(!first.alive(previous)&&!first.alive(a)&&next.key!=previous.key&&
              !first.has<Tag>(next)&&!first.get<State>(next),"stale local id or component");
        previous=next;
        check(first.destroy(next),"recycled deletion");
    }
    check(first.size()==1&&first.alive(other),"unrelated entity lost");
    first.revoke();
    auto revived=first.find("sensors","same");
    check(!first.alive(other)&&revived.key==other.key&&revived.world!=other.world,"epoch alias");
    check(!first.remove<State>(other)&&first.get<State>(revived)->value==17,"stale mutation");
}
void resources() {
    ecs::Registry db;
    auto h=db.create("material","m");
    auto asset=std::make_shared<const Blob>(Blob{17});
    std::weak_ptr<const Blob> retired=asset;
    db.attach<Blob>(h,asset);
    asset.reset();
    check(!db.retain<State>(h),"resource type confusion");
    rejects([&]{db.attach<Blob>(h,nullptr);},"Missing resource");
    rejects([&]{db.attach<Blob>(h,std::make_shared<const Blob>());},"Duplicate component");
    auto pending=db.retain<Blob>(h);
    check(pending&&pending->value==17&&db.destroy(h),"resource load");
    auto replacement=db.create("material","m");
    db.attach<Blob>(replacement,std::make_shared<const Blob>(Blob{41}));
    check(!db.retain<Blob>(h)&&pending->value==17&&db.retain<Blob>(replacement)->value==41,"resource ABA");
    check(!retired.expired(),"snapshot retired early");
    pending.reset();
    check(retired.expired(),"leaked retired resource");
}
Json read(const fs::path& file) {
    std::ifstream in(file);
    return Json::parse(in);
}

void stage(const fs::path& dir) {
    for(const auto* file:{"authoring/studio.ir.json","creation/meeting.ir.json","creation/tidelight.ir.json"}) {
        auto data=read(dir/file);
        auto description=studio::score_test::readWorld(data);
        const auto& world=*description;
        ecs::Scene scene(description);
        check(&scene.layout()==description.get()&&scene.registry().retain<studio::World>(scene.stage())==description,
              "duplicated or missing layout");
        rejects([&]{scene.registry().destroy(scene.stage());},"Rebuild");
        check(scene.physical(studio::propBody)==scene.object("$prop"),"prop alias");
        check(!scene.physical(studio::noBody)&&!scene.poseOwner(0),"sentinel draw/solver record");
        check(scene.poseOwner(2)==scene.object("$hand"),"hand slot");
        for(std::uint32_t i=0;i<world.instances.size();++i) {
            auto handle=scene.object(world.names.at(i+1));
            auto draw=scene.draw(handle);
            const auto& part=world.instances[i];
            check(draw&&draw->instance==i&&draw->pose==part.object&&draw->relative==part.relative,"draw alias");
            if(part.relative) {
                auto owner=scene.poseOwner(draw->pose);
                check(owner&&owner!=handle&&scene.body(owner)&&!scene.body(handle),"part became a collider");
            }
        }
        for(std::uint32_t i=0;i<world.physics.bodies.size();++i) {
            auto id=world.physics.bodies[i].id;
            const auto who=scene.physical(id);
            auto body=scene.body(who);
            check(who&&who==scene.object(world.names[id])&&body&&body->id==id&&body->config==i,"body map");
            if(world.physics.bodies[i].mass>0)check(scene.poseOwner(body->pose)==who,"dynamic draw slot");
            else check(body->pose==0,"static draw slot");
        }
        for(std::uint32_t i=0;i<world.drives.size();++i) {
            auto binding=scene.body(scene.physical(world.drives[i].id));
            check(binding&&binding->drive==i,"drive binding");
        }
        auto old=scene.stage();
        auto first=scene.object(world.names[1]);
        scene.reset();
        check(!scene.alive(old)&&!scene.draw(first)&&scene.stage().world!=old.world,"loop restored lease");
        check(scene.draw(scene.object(world.names[1])).has_value(),"lost scene binding on reset");
        std::cout<<file<<" instances="<<world.instances.size()<<" solver="<<world.physics.bodies.size()<<" PASS\n";
    }
}
void importLease(const fs::path& dir) {
    auto model=dir/"assets/characters/studio.glb";
    auto incoming=std::async(std::launch::async,[model] {
        studio::Character source;
        source.load(model);
        return source.imported();
    });
    auto lease=incoming.get();
    std::weak_ptr<const studio::CharacterAsset> observer=lease;
    {
        auto a=studio::Character::instantiate(lease);
        auto b=studio::Character::instantiate(lease);
        lease.reset();
        check(a.sharesAsset(b)&&!observer.expired(),"immutable import lifetime");
        auto before=b.eyeCenter();
        studio::CharacterPose pose;
        pose.yaw=1.f;
        a.update(pose);
        check(b.eyeCenter()==before,"instance mutated another pose");
        rejects([]{(void)studio::Character::instantiate({});},"missing immutable");
    }
    check(observer.expired(),"unreleased import");
}
void cast(const fs::path& dir) {
    auto layout=studio::score_test::readWorld(read(dir/"creation/tidelight.ir.json"));
    auto model=ecs::Model::describe(dir/"assets/characters/studio.glb",{});
    auto other=ecs::Model::describe(dir/"assets/characters/companion.glb",{});
    check(model.expressions&&model.mesh.bytes&&model!=other,"model identity");
    ecs::Scene active(layout);
    active.registry().create("actor","unbound");
    active.registry().create("object","unbound");
    check(!active.actor("unbound")&&!active.object("unbound"),"name alone impersonated a compiled actor or object");
    auto lead=active.bindActor("$lead",model);
    const auto& label=layout->names[1];
    auto copy=active.bindActor(label,model);
    auto actor=active.bindActor("partner",other);
    check(active.actorCount()==3&&active.performer(0)==lead&&active.actor(label)==copy&&
          active.object(label)!=copy&&active.member(copy)->source==0&&active.member(actor)->source==2,"actor slots");
    check(active.model(lead)==active.model(copy)&&active.model(lead)!=active.model(actor),"asset variant sharing");
    auto altered=model;
    altered.options.stabilizeSleeves=!altered.options.stabilizeSleeves;
    check(active.member(active.bindActor("detail",altered))->source==3,"import options aliased");
    altered=model;
    ++altered.expressions->bytes;
    check(active.member(active.bindActor("changed",altered))->source==4,"new expression profile aliased");
    rejects([&]{active.bindActor("partner",model);},"Duplicate entity");
    check(active.actorCount()==5,"failed registration left a partial actor");
    auto frozen=active.bindActor("within-candidate",model.path,model.options);
    check(active.member(frozen)->source==0&&active.model(frozen)==active.model(lead),
          "same path did not reuse first descriptor");
    auto lease=active.model(actor);
    ecs::Scene reloaded(layout);
    auto newer=reloaded.bindActor("partner",model);
    check(!reloaded.model(actor)&&!reloaded.member(lead)&&!active.alive(newer)&&
          *reloaded.model(newer)!=*lease&&active.model(actor)==lease,"same-name model alias");
    active.reset();
    check(!active.member(actor)&&!active.model(actor)&&active.model(active.actor("partner"))==lease,"stale actor token");
}
void corrupt(const fs::path& dir) {
    auto ir=read(dir/"creation/tidelight.ir.json");
    auto changed=std::make_shared<studio::World>(*studio::score_test::readWorld(ir));
    const auto index=changed->physics.bodies.at(0).id-1;
    changed->instances.at(index).object+=1;
    rejects([&]{ecs::Scene wrong(changed);},"lanes disagree");
    ir["world"]["instances"][0]["name"]="$hand";
    rejects([&]{(void)studio::score_test::readWorld(ir);},"world name");
}
}
int main(int argc,char** argv)try {
    if(argc!=2)throw std::invalid_argument("studio_entities_check ENGINE_ROOT");
    components();resources();stage(argv[1]);importLease(argv[1]);cast(argv[1]);corrupt(argv[1]);
    std::cout<<"resource leases / invalidation / isolation PASS\n";
} catch(const std::exception& ex){std::cerr<<ex.what()<<'\n';return 1;}
