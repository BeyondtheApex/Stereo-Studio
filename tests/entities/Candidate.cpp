#include "runtime/Jobs.hpp"
#include "runtime/jobs/ProgramReload.hpp"
#include "core/Document.hpp"
#include <chrono>
#include <future>
#include <iostream>

namespace {
using namespace studio;
namespace ecs=studio::entities;
using namespace std::chrono_literals;

void check(bool accepted,std::string_view problem) {
    if(!accepted)throw std::runtime_error(std::string(problem));
}
template<class Poll> void until(Poll&& fn) {
    const auto deadline=std::chrono::steady_clock::now()+30s;
    while(!fn()) {
        check(std::chrono::steady_clock::now()<deadline,"import timeout");
        std::this_thread::yield();
    }
}

void playback(const fs::path& file,const Program& program,ecs::Candidate& live,
              const ecs::ImportContext& source,int workers) {
    const auto owner=std::this_thread::get_id();
    auto old=live.objects->actor("$lead");
    auto shared=live.objects->imported(old);
    std::optional<ProgramReload::Prepared> result;
    std::uint32_t samples{};
    {
        Jobs jobs(workers);
        ProgramReload background(file,{},false,jobs,50ms,source);
        Jobs::Plan playback;
        playback.add("actor");playback.add("lead");playback.seal();
        float at{};
        auto actor=[&]{live.cast.roles[0].sample(at,true);};
        auto lead=[&]{
            program.evaluate(at,live.initial);
            live.graph.update(live.actor,live.initial.pose);
        };
        const std::array bindings{Jobs::task(actor),Jobs::task(lead)};
        auto wanted=background.request();
        until([&] {
            result=background.poll();
            if(result)return true;
            at=(samples%180u)/90.f;
            jobs.run(playback,bindings);
            ++samples;
            return false;
        });
        check(result->revision==wanted&&result->candidate&&samples>0,"missed concurrent preparation");
        check(result->reusedDocument&&result->program.sameSource(program),
              "an unchanged source was parsed again");
        check(result->decoded<=result->finish&&result->onPool==(workers>0),"candidate timing/backend");
        background.published(result->candidate->assets);
    }
    // Poller and workers no longer exist. The owner must still have a complete,
    // uniquely owned scene, with no dependencies on their lifetime.
    auto& next=*result->candidate;
    check(next.checkedPackage==file.parent_path()/result->program.shaderModule(),
          "missing worker-side package inspection");
    check(next.producer!=owner&&next.loaded==0&&next.reused==2,"asset thread or import reuse");
    check(next.objects->world()!=old.world&&!next.objects->alive(old),"stale candidate address");
    check(next.objects->imported(next.objects->performer(0))==shared&&next.sameUploads(live.cast),
          "lost immutable imported asset");
    check(&next.actor!=&live.actor&&&next.cast.roles[0].character!=&live.cast.roles[0].character,
          "live actor was borrowed");
    check(next.cast.members[0].character==&next.actor&&next.cast.members[1].character==&next.cast.roles[0].character,
          "dangling cast reference");
    const auto before=live.actor.eyeCenter();
    result->program.evaluate(.12f,next.initial);
    next.graph.update(next.actor,next.initial.pose);
    next.cast.roles[0].sample(.12,true);
    check(live.actor.eyeCenter()==before,"candidate changed the live pose");
    auto attempt=std::async(std::launch::async,[&]{
        try{(void)next.objects->world();}
        catch(const std::logic_error&){return true;}
        return false;
    });
    check(attempt.get(),"registry ownership not transferred");
    bool sealed=false;
    auto actor=next.objects->actor("$lead");
    try{next.objects->bindActor("late",*next.objects->model(actor));}
    catch(const std::invalid_argument&){sealed=true;}
    check(sealed&&next.objects->actorCount()==2,"published cast changed without recompilation");
    next.objects->reset();
    check(!next.objects->imported(actor)&&next.objects->imported(next.objects->actor("$lead"))==shared,
          "lease and address incorrectly coupled");
    Cast installed;
    installed=std::move(next.cast);
    check(installed.members.at(1).character==&installed.roles[0].character,"moved role address");
    std::cout<<"preparation workers="<<workers<<" concurrent_samples="<<samples<<" PASS\n";
}

void supersede(const fs::path& file,ecs::ImportContext roots) {
    Jobs jobs(3);
    roots.assets.reset();
    ProgramReload live(file,{},false,jobs,5ms,roots);
    live.request();
    until([&] {
        check(!live.poll(),"unexpected same-poll construction");
        return live.submissions()!=0;
    });
    std::uint64_t latest{};
    for(int i=0;i<12;++i)latest=live.request();
    until([&] {
        auto result=live.poll();
        if(!result)return false;
        check(result->revision==latest&&result->candidate&&result->candidate->loaded==2,
              "stale actor import activated");
        return true;
    });
    check(live.submissions()==2&&!live.poll(),"unbounded obsolete CPU preparations");
}

void badPackage(const fs::path& file,ecs::ImportContext roots){
    // Even when the watched program is identical, a material package may
    // have been replaced. Always check it before admitting a candidate.
    roots.inspectPackage=[](const fs::path&,const Program&)->fs::path{
        throw std::runtime_error("changed scene package");
    };
    Jobs jobs(2);
    ProgramReload live(file,{},false,jobs,5ms,std::move(roots));
    live.request();
    until([&] {
        try {check(!live.poll(),"invalid package admitted");}
        catch(const std::exception& e){
            check(std::string_view(e.what())=="changed scene package","lost package diagnostic");
            return true;
        }
        return false;
    });
}

void abandon(const fs::path& file,ecs::ImportContext roots,int workers) {
    std::weak_ptr<const ecs::ImportContext::Catalog> witness;
    {
        Jobs jobs(workers);
        // This catalog is deliberately empty, forcing a fresh import if
        // cancellation loses the race against compilation.
        roots.assets=std::make_shared<ecs::ImportContext::Catalog>();
        witness=roots.assets;
        ProgramReload live(file,{},false,jobs,5ms,std::move(roots));
        live.request();
        if(workers)until([&] {
            check(!live.poll(),"unexpected synchronous import");
            return live.submissions()!=0;
        });
        // Reader, pending ticket, prepared CPU assets and then Jobs shutdown.
    }
    check(witness.expired(),"background import retained a closed world");
}
}

int main(int argc,char** argv)try {
    if(argc!=2)throw std::invalid_argument("studio_entities_candidate ENGINE_ROOT");
    const auto root=fs::absolute(argv[1]);
    const auto file=root/"creation/meeting.ir.json";
    auto program=Program::read(core::Document::read(file,Program::maxSourceBytes,true));
    ecs::ImportContext roots{root,{},root,{}};
    roots.inspectPackage=[](const fs::path& document,const Program& input){
        return document.parent_path()/input.shaderModule();
    };
    auto live=ecs::Candidate::build(file,program,roots);
    check(live->checkedPackage.empty(),"foreground installation incorrectly certified");
    check(live->loaded==2&&live->assets->models.size()==2&&live->assets->files.size()>=4&&live->producer==roots.owner,"initial import");
    roots.assets=live->assets;
    std::stop_source stop;
    stop.request_stop();
    bool cancelled=false;
    try{(void)ecs::Candidate::build(file,program,roots,stop.get_token());}
    catch(const jobs::Cancelled&){cancelled=true;}
    check(cancelled,"candidate ignored cancellation");
    supersede(file,roots);
    badPackage(file,roots);
    for(int workers:{0,1,4}) {
        playback(file,program,*live,roots,workers);
        for(int i=0;i<4;++i)abandon(file,roots,workers);
    }
    std::cout<<"isolated candidate / lease / shutdown PASS\n";
} catch(const std::exception& ex){std::cerr<<ex.what()<<'\n';return 1;}
