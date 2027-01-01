// CPU-only companion to the validated full-player comparison. Same Program,
// meshes and dense Cast sampling on both sides. No alternate product path.
#include "runtime/StudioSource.hpp"
#include "runtime/Cast.hpp"
#include "WorldInput.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numeric>

namespace {
using namespace studio;
namespace ecs=studio::entities;
using Time=std::chrono::steady_clock;
using Json=nlohmann::json;
struct Role {
    std::string name;
    ecs::Model asset;
};
double elapsed(Time::time_point t) {
    return std::chrono::duration<double,std::micro>(Time::now()-t).count();
}
void require(bool ok,std::string_view reason) {
    if(!ok)throw std::runtime_error(std::string(reason));
}
void timeCase(const fs::path& file,int count) {
    auto program=Program::read(file);
    const auto ir=StudioSource::exportDocument(program);
    Evaluation initial;
    program.init(initial);
    auto world=initial.scene.world;
    const auto resolve=[&](const fs::path& path) {
        const auto dir=file.parent_path();
        if(fs::is_regular_file(dir/path))return dir/path;
        return dir.parent_path()/path;
    };
    std::vector<Role> roles;
    auto add=[&](const wire::SkeletonInput* record,std::string name) {
        auto path=resolve(utf8Path(Animation::asset(record).value_or("assets/characters/studio.glb")));
        roles.push_back({std::move(name),ecs::Model::describe(path,Animation::importOptions(record))});
    };
    add(program.skeletonInput(),"$lead");
    if(auto cast=program.castInput())for(const auto& obj:cast->roles)add(&obj.skeleton,obj.name);

    auto bind=[&](ecs::Scene& scene){
        for(const auto& role:roles)scene.bindActor(role.name,role.asset);
    };
    Json result={{"program",file.filename().string()},{"actors",roles.size()},
                 {"objects",world->instances.size()},{"bodies",world->physics.bodies.size()},
                 {"samples",count},{"warmup",8}};
    // Independent, alternating samples. The first side parses the identical
    // World. The second also installs the new compiled ownership table.
    auto measure=[&](bool extra){
        auto begin=Time::now();
        auto layout=studio::score_test::readWorld(ir);
        if(extra) {
            ecs::Scene scene(layout);
            bind(scene);
            require(scene.actorCount()==roles.size(),"missing stage");
        }
        require(layout->instances.size()==world->instances.size(),"changed layout");
        return elapsed(begin);
    };
    // Isolate file metadata and actor binding with the exact same variants.
    // Both sides must choose identical source slots before we record a sample.
    auto bindFiles=[&](bool frozen) {
        ecs::Scene scene(world);
        const auto start=Time::now();
        for(const auto& role:roles) {
            auto& model=role.asset;
            if(frozen)scene.bindActor(role.name,model.path,model.options);
            else scene.bindActor(role.name,ecs::Model::describe(model.path,model.options));
        }
        const auto us=elapsed(start);
        for(std::uint32_t i=0;i<roles.size();++i) {
            const auto who=scene.performer(i);
            auto first=std::ranges::find(roles,roles[i].asset,&Role::asset);
            auto ref=scene.member(who);
            require(ref&&ref->source==std::uint32_t(first-roles.begin())&&
                    *scene.model(who)==roles[i].asset,"incorrect variant deduplication");
        }
        return us;
    };
    for(int i=-8;i<count;++i) {
        const bool bFirst=i%2!=0;
        const auto first=measure(bFirst),second=measure(!bFirst);
        auto t=Time::now();
        for(const auto& role:roles) {
            auto descriptor=ecs::Model::describe(role.asset.path,role.asset.options);
            require(descriptor==role.asset,"model changed");
        }
        const auto metadata=elapsed(t);
        t=Time::now();
        auto scene=std::make_unique<ecs::Scene>(world);
        bind(*scene);
        const auto creation=elapsed(t);
        require(scene->actorCount()==roles.size(),"role binding");
        t=Time::now();
        scene.reset();
        const auto retire=elapsed(t);
        const auto filesA=bindFiles(bFirst),filesB=bindFiles(!bFirst);
        if(i>=0) {
            result["files_per_role_us"].push_back(bFirst?filesB:filesA);
            result["files_once_us"].push_back(bFirst?filesA:filesB);
            result["world_us"].push_back(bFirst?second:first);
            result["world_and_bind_us"].push_back(bFirst?first:second);
            result["describe_us"].push_back(metadata);
            result["bind_us"].push_back(creation);
            result["retire_us"].push_back(retire);
        }
    }

    // Exercise the very same compile path as Session::install. Sampling no
    // longer needs access to a registry, including its name and model cache.
    auto scene=std::make_unique<ecs::Scene>(world);
    Character lead;
    lead.load(roles.front().asset.path,roles.front().asset.options);
    Animation animation;
    animation.compile(program.skeletonInput(),program.declaredDuration(),lead,resolve);
    Cast cast;
    cast.compile(program,lead,roles.front().asset,resolve,*scene,[](const ecs::Model& model) {
        Character actor;
        actor.load(model.path,model.options);
        return actor;
    });
    cast.selectArmCaches(lead);
    require(cast.members.size()==roles.size(),"role count");
    for(std::uint32_t i=0;i<roles.size();++i) {
        auto h=scene->actor(roles[i].name);
        require(scene->member(h)->slot==i&&scene->member(h)->source==cast.members[i].source,"model alias");
    }
    auto sample=[&](const char* metric){
        std::uint64_t digest=14695981039346656037ull;
        for(int i=-8;i<count;++i) {
            auto seconds=double(std::max(i,0))*program.duration()/count;
            const auto start=Time::now();
            program.evaluate(float(seconds),initial);
            animation.update(lead,initial.pose);
            for(auto& role:cast.roles)role.sample(seconds,true);
            const auto us=elapsed(start);
            if(i<0)continue;
            for(const auto& member:cast.members)
                for(auto p:{member.character->eyeCenter(),member.character->leftHand(),member.character->rightHand()})
                    for(auto v:{p.x,p.y,p.z}) {
                        require(std::isfinite(v),"non-finite pose");
                        digest=(digest^std::bit_cast<std::uint32_t>(v))*1099511628211ull;
                    }
            result[metric].push_back(us);
        }
        return digest;
    };
    auto digest=sample("sample_us");
    scene.reset();
    require(sample("detached_us")==digest,"sampling depends on expired binding data");
    result["pose_digest"]=digest;
    std::cout<<result.dump()<<'\n';
}
} // namespace
int main(int argc,char** argv)try {
    if(argc!=3)throw std::invalid_argument("studio_entities_cost INPUT.IR.JSON SAMPLES");
    const auto n=std::stoi(argv[2]);
    require(n>=8&&n<=32768,"sample count");
    timeCase(fs::absolute(argv[1]),n);
} catch(const std::exception& ex){std::cerr<<ex.what()<<'\n';return 1;}
