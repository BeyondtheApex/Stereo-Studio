#include "runtime/Jobs.hpp"
#include "runtime/jobs/ProgramReload.hpp"
#include <future>
#include <iostream>
#include <random>
#ifdef _WIN32
#include <cstdio>
#include <share.h>
#endif

namespace {
using namespace studio;
using namespace std::chrono_literals;

void check(bool condition,const char* message) {
    if(!condition)throw std::runtime_error(message);
}
template<class F> void until(F&& complete) {
    auto deadline=std::chrono::steady_clock::now()+5s;
    while(!complete()){
        if(std::chrono::steady_clock::now()>deadline)throw std::runtime_error("test timeout");
        std::this_thread::yield();
    }
}
struct Source {
    fs::path path;
    std::string reference;
    Program baseline;
    explicit Source(const fs::path& source) {
        path=fs::temp_directory_path()/("studio-reload-"+std::to_string(std::random_device{}())+".json");
        check(fs::copy_file(source,path),"test copy failed");
        std::ifstream file(path,std::ios::binary);
        reference.assign(std::istreambuf_iterator<char>(file),{});
        check(!reference.empty()&&reference.size()<=Program::maxSourceBytes,"source length");
        baseline=Program::read(path);
        check(baseline.keyCount()>0,"expected an animated workload");
    }
    ~Source(){std::error_code ec;fs::remove(path,ec);}
    void replace(std::string_view value) const {
        std::ofstream output(path,std::ios::binary|std::ios::trunc);
        output<<value;
        output.close();
        check(bool(output),"test save failed");
    }
};

void verify(const ProgramReload::Prepared& result,uint64_t expected,bool parallel,const Source& file) {
    check(result.revision==expected&&result.bytes==file.reference.size(),"stale reload result");
    check(result.onPool==parallel,"decode backend");
    check(result.program.duration()==file.baseline.duration()&&
          result.sequence.duration==Sequence::read(file.baseline).duration&&
          result.program.trackCount()==file.baseline.trackCount()&&
          result.program.keyCount()==file.baseline.keyCount(),"unprepared program");
    check(result.begin<=result.read&&result.read<=result.parse&&result.parse<=result.finish,"invalid timeline");
}
void run(const Source& file,int workers) {
    Jobs pool(workers);
    ProgramReload reload(file.path,{},false,pool);
    check(!reload.poll(),"manual request triggered spontaneously");
    uint64_t published=0;
    auto success=[&](uint64_t expected){
        until([&]{
            auto result=reload.poll();
            if(!result)return false;
            verify(*result,expected,workers!=0,file);
            reload.retire(*result);
            ++published;
            return true;
        });
        check(!reload.poll(),"duplicate result");
    };
    success(reload.request());
    success(reload.request()); // unchanged timestamp but explicit request
    auto reject=[&]{
        reload.request();
        until([&]{
            std::optional<ProgramReload::Prepared> candidate;
            try {candidate=reload.poll();}
            catch(const std::exception&){return true;}
            check(!candidate,"invalid IR published");
            return false;
        });
        check(!reload.poll(),"error delivered twice");
    };
    file.replace(file.reference+"INVALID");
    reject();
    file.replace("");
    reject();
    fs::resize_file(file.path,Program::maxSourceBytes+1);
    reject();
    file.replace(file.reference);
    uint64_t latest=0;
    for(int i=0;i<64;++i)latest=reload.request();
    success(latest);
    if(workers) {
        // Let an older completed decode wait in the queue without polling it,
        // then supersede it. Neither a stale success nor a stale exception
        // may activate the older program on the owner.
        auto n=reload.submissions();
        reload.request();
        until([&]{check(!reload.poll(),"same-poll consumption");return reload.submissions()!=n;});
        success(reload.request());
    }
    // Exercise repeated handoff with the monitor disabled, even when there
    // are zero pool workers. No extra file revisions may appear.
    for(unsigned i=0;i<12;++i)success(reload.request());
    until([&]{
        check(!reload.poll(),"disposal triggered a new read");
        return reload.retirements()==published;
    });
    std::cout<<"reload workers="<<workers<<" requests="<<reload.revision()
             <<" decoded="<<reload.submissions()<<" PASS\n";
}
void observed(const Source& file) {
    Jobs pool(2);
    auto previous=ProgramReload::stamp(file.path);
    fs::last_write_time(file.path,fs::last_write_time(file.path)-5s);
    ProgramReload reload(file.path,previous,true,pool,5ms);
    using Catalog=entities::ImportContext::Catalog;
    auto signal=std::make_shared<std::promise<std::thread::id>>();
    auto released=signal->get_future();
    reload.published(std::shared_ptr<const Catalog>(new Catalog,[signal](const Catalog* p){
        delete p;
        signal->set_value(std::this_thread::get_id());
    }));
    auto discard=std::make_shared<std::promise<std::thread::id>>();
    auto disposed=discard->get_future();
    auto next=std::make_shared<const Catalog>();
    std::weak_ptr<const Catalog> live=next;
    until([&]{
        auto result=reload.poll();
        if(!result)return false;
        verify(*result,1,true,file);
        result->candidate=std::make_unique<entities::Candidate>();
        result->candidate->assets=std::shared_ptr<const Catalog>(new Catalog,[discard](const Catalog* p){
            delete p;
            discard->set_value(std::this_thread::get_id());
        });
        reload.retire(*result,std::move(next));
        check(!result->candidate&&result->revision==1,"Retirement lost the report or retained the scene");
        return true;
    });
    auto changed=fs::last_write_time(file.path)-2s;
    fs::last_write_time(file.path,changed);
    until([&]{
        auto result=reload.poll();
        if(!result)return false;
        verify(*result,2,true,file);
        reload.retire(*result);
        return true;
    });
    until([&]{check(!reload.poll(),"extra monitored revision");return reload.retirements()==2;});
    check(released.wait_for(0s)==std::future_status::ready&&released.get()!=std::this_thread::get_id(),
          "Retirement held or destroyed the old catalog on the frame owner");
    check(disposed.wait_for(0s)==std::future_status::ready&&disposed.get()!=std::this_thread::get_id(),
          "Retirement left a discarded CPU scene on the frame owner");
    check(!live.expired(),"Retirement released the active catalog");
    // Replace the file without changing its length or last-write time.
    auto replacement=file.path;
    replacement+=".next";
    check(fs::copy_file(file.path,replacement),"replacement copy");
    fs::last_write_time(replacement,changed);
    fs::rename(replacement,file.path);
    check(fs::last_write_time(file.path)==changed,"changed last-write timestamp");
    until([&]{
        auto result=reload.poll();
        if(!result)return false;
        verify(*result,3,true,file);
        return true;
    });
}
#ifdef _WIN32
void writerLock(const Source& file) {
    Jobs pool(0);
    ProgramReload reload(file.path,ProgramReload::stamp(file.path),false,pool);
    // Hold a valid file unreadable until the reader observes a sharing
    // violation. No sleeps or assumed reader startup delays on the owner.
    std::unique_ptr<std::FILE,decltype(&std::fclose)> lock(
        _wfsopen(file.path.c_str(),L"rb",_SH_DENYRW),&std::fclose);
    check(bool(lock),"Could not lock program");
    auto revision=reload.request();
    until([&]{
        check(!reload.poll(),"Read an exclusively held file");
        return reload.retries()!=0;
    });
    lock.reset();
    until([&]{
        auto result=reload.poll();
        if(!result)return false;
        verify(*result,revision,false,file);
        return true;
    });
    check(reload.revision()==revision,"Open retry issued another reload");
}
#endif
void saturated(const Source& file) {
    std::atomic<bool> started=false;
    Jobs pool(1);
    auto hold=pool.trySubmit(12,[&](std::stop_token stop) {
        started=true;
        until([&]{return stop.stop_requested();});
    });
    until([&]{return started.load();});
    ProgramReload reload(file.path,{},false,pool);
    reload.request();
    auto poll=[&]{check(!reload.poll(),"saturation activated invalid program");};
    until([&]{poll();return reload.backpressure()!=0;});
    auto latest=reload.request();
    int frames=0;
    Jobs::Plan foreground;
    auto produced=foreground.add("produce");
    foreground.add("present",{produced});
    foreground.seal();
    auto produce=[]{};
    auto present=[&]{++frames;};
    const std::array bindings{Jobs::task(produce),Jobs::task(present)};
    for(int i=0;i<100;++i) {
        poll();
        pool.run(foreground,bindings);
    }
    check(frames==100&&reload.submissions()==0,"owner waited for a background worker");
    hold->cancel();
    until([&]{
        auto result=reload.poll();
        if(!result)return false;
        verify(*result,latest,true,file);
        return true;
    });
    check(reload.submissions()==1,"accepted a stale save under pressure");
}
void negotiate(const Source& file){
    Jobs pool(1);
    const auto owner=std::this_thread::get_id();
    std::atomic<int> state{},polled{};
    auto probe=[&](const Program& p){
        check(owner!=std::this_thread::get_id()&&p.keyCount()==file.baseline.keyCount(),
              "Invalid thread or input during cold negotiation");
        const auto choice=state.load();
        ++polled;
        if(choice<0)throw std::invalid_argument("Cold provider refused");
        return choice>0;
    };
    ProgramReload reload(file.path,{},false,pool,5ms,{},probe);
    reload.request();
    until([&]{check(!reload.poll(),"Activated incomplete handoff");return polled>=2;});
    check(reload.waitingInputs()==1,"Missing cold input backpressure");
    auto free=pool.trySubmit(77,[](std::stop_token){return 41;});
    check(bool(free),"Pending input used a pool ticket");
    until([&]{check(!reload.poll(),"Published before producer");return free->ready();});
    check(free->take(77)==41,"Blocked host work during handoff");
    const auto newer=reload.request();
    state=1;
    until([&]{
        auto result=reload.poll();
        if(!result)return false;
        verify(*result,newer,false,file);
        check(!reload.waitingInputs(),"Stale waiting revision");
        return true;
    });
    state=-1;
    reload.request();
    until([&]{
        try{check(!reload.poll(),"Published refused input");}
        catch(const std::invalid_argument&){return true;}
        return false;
    });
    state=0;
    const auto before=polled.load();
    reload.request();
    until([&]{return polled.load()>=before+2;});
    // The destructor must cancel an incomplete transfer without a provider.
}
void abandon(const Source& file) {
    Jobs pool(2);
    for(int n=0;n!=32;++n) {
        ProgramReload reload(file.path,{},false,pool);
        reload.request();
        if(n%2)until([&]{(void)reload.poll();return reload.submissions()!=0;});
        // Neither reader nor a running CPU job may retain pointers to reload.
    }
}
}
int main(int argc,char** argv)try {
    if(argc!=2)throw std::invalid_argument("studio_jobs_reload SOURCE.ir.json");
    Source file(argv[1]);
    run(file,0);run(file,1);run(file,4);
    observed(file);saturated(file);negotiate(file);abandon(file);
#ifdef _WIN32
    writerLock(file);
#endif
    std::cout<<"reload observation saturation shutdown PASS\n";
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
