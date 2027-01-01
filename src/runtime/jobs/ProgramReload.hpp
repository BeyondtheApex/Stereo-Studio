#pragma once
#include "Executor.hpp"
#include "runtime/Sequence.hpp"
#include "runtime/entities/Candidate.hpp"
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

namespace studio {

// Only the owner polls a Ticket or publishes a result. The reader handles
// files, retired CPU data and optional cold input handoffs. Vulkan resources
// stay on their owners. A retryable handoff never occupies a pool worker.
class ProgramReload final {
    using Clock=std::chrono::steady_clock;
    using Time=Clock::time_point;
public:
    using Stamp=std::optional<assets::FileState>;
    using Probe=std::function<bool(const Program&)>;
    static constexpr auto defaultPeriod=std::chrono::milliseconds(175);
    static Stamp stamp(const fs::path& path) {
        try {return assets::inspect(path);}
        catch(const fs::filesystem_error&) {return {};}
    }
    struct Prepared {
        Program program;
        Sequence sequence;
        uint64_t revision{};
        size_t bytes{};
        Time begin{},read{},parse{},decoded{},finish{};
        bool onPool{};
        std::unique_ptr<entities::Candidate> candidate;
        bool reusedDocument{};
    };
private:
    struct Source {
        fs::path path;
        std::string bytes;
        std::optional<entities::ImportContext> imports;
        Time begin{},read{};
        uint64_t revision{};
    };
    using Payload=std::shared_ptr<Source>;
    struct Reply {
        Payload raw;
        std::optional<Prepared> prepared;
        std::exception_ptr error;
        uint64_t revision{};
    };

    const fs::path path;
    const bool monitor,parallel;
    const std::chrono::milliseconds interval;
    Jobs& jobs;
    Probe preflight;
    // Source captures a copy on the reader. The frame loop never enters an
    // asset lock. Only an accepted replacement publishes a new catalog.
    std::optional<entities::ImportContext> roots;
    std::atomic<std::shared_ptr<const entities::ImportContext::Catalog>> active;
    std::atomic<uint64_t> requested{},awaiting{};
    std::mutex wakeMutex;
    std::condition_variable_any wake;
    // One owner-side slot retries a failed nonblocking handoff. One reader
    // slot holds the next disposal. A new publication cannot displace either.
    struct Retired {
        Program program;
        Sequence sequence;
        std::unique_ptr<entities::Candidate> candidate;
        std::shared_ptr<const entities::ImportContext::Catalog> assets;
    };
    std::optional<Retired> retained,disposal;
    std::atomic<uint64_t> disposed{};
    mutable std::atomic<uint64_t> openRetries{};

    bool handoff(){
        if(!retained)return true;
        {
            std::unique_lock lock(wakeMutex,std::try_to_lock);
            if(!lock||disposal)return false;
            disposal.emplace(std::move(*retained));
            retained.reset();
        }
        wake.notify_one();
        return true;
    }

    // A replacement is always a complete IR, never a delta. Consecutive
    // saves can coalesce. Keep at most one reply and one admitted decode.
    std::mutex mailbox;
    std::atomic<bool> ready{};
    Reply reply;
    Payload waiting;
    std::optional<jobs::Ticket<Prepared>> decoding;
    uint64_t blocked{},submitted{};
    std::jthread reader; // destroyed and joined before its inputs

    static Prepared parse(const Source& src,bool worker,std::stop_token stop) {
        auto start=Clock::now();
        if(stop.stop_requested())throw jobs::Cancelled();
        bool reused{};
        auto program=src.imports&&src.imports->assets?
            Program::reload(src.path,src.bytes,src.imports->assets->program,reused):
            Program::decode(src.path,src.bytes);
        if(stop.stop_requested())throw jobs::Cancelled();
        auto sequence=Sequence::read(program);
        const auto decoded=Clock::now();
        std::unique_ptr<entities::Candidate> candidate;
        if(src.imports) {
            if(src.imports->owner==std::this_thread::get_id())
                throw std::logic_error("Background import dispatched on frame owner");
            candidate=entities::Candidate::build(src.path,program,*src.imports,stop,&sequence);
        }
        return {std::move(program),std::move(sequence),src.revision,src.bytes.size(),
                src.begin,src.read,start,decoded,Clock::now(),worker,std::move(candidate),reused};
    }

    Payload read(uint64_t revision,std::stop_token stop) const {
        auto begin=Clock::now();
        auto src=std::make_shared<Source>();
        src->path=path;
        if(roots) {
            src->imports=roots;
            src->imports->assets=active.load(std::memory_order_acquire);
        }
        src->revision=revision;
        src->begin=begin;
        if(!std::filesystem::is_regular_file(path))
            throw std::runtime_error("No regular program file to reload");
        const auto n=std::filesystem::file_size(path);
        if(!n||n>Program::maxSourceBytes)
            throw std::runtime_error("Invalid program file size");
        // A replacement may have its final timestamp before the writer's
        // handle is shareable on Windows. A missed open with that timestamp
        // would otherwise suppress all retries until another save.
        std::ifstream file;
        for(unsigned attempt=0;!file.is_open();++attempt){
            if(stop.stop_requested()||revision!=requested.load())return {};
            file.clear();
            file.open(path,std::ios::binary);
            if(file.is_open())break;
            if(attempt==5)throw std::runtime_error("Unable to open program");
            openRetries.fetch_add(1,std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(1u<<attempt));
        }
        src->bytes.resize(size_t(n));
        for(size_t i=0;i<n;) {
            if(stop.stop_requested()||revision!=requested.load())return {};
            const auto chunk=std::min<size_t>(size_t(n)-i,256*1024);
            if(!file.read(src->bytes.data()+i,std::streamsize(chunk)))
                throw std::runtime_error("Program truncated while reading");
            i+=chunk;
        }
        if(file.peek()!=std::char_traits<char>::eof()||file.bad())
            throw std::runtime_error("Program changed while reading");
        src->read=Clock::now();
        return src;
    }
    bool negotiate(const Program& program,uint64_t revision,Stamp known,std::stop_token stop){
        struct Clear {
            std::atomic<uint64_t>& stamp;
            ~Clear(){stamp.store(0,std::memory_order_release);}
        } clear{awaiting};
        auto scan=Clock::now()+interval;
        while(!stop.stop_requested()&&revision==requested.load()){
            if(preflight(program))return true;
            if(!awaiting.load(std::memory_order_relaxed))awaiting.store(revision,std::memory_order_release);
            if(monitor&&Clock::now()>=scan){
                // A new file supersedes a slow provider even when there is
                // no IPC client to request the next revision explicitly.
                if(stamp(path)!=known)return false;
                scan=Clock::now()+interval;
            }
            std::unique_lock lock(wakeMutex);
            wake.wait_for(lock,stop,std::chrono::milliseconds(2),[&]{return requested.load()!=revision;});
        }
        return false;
    }
    void observe(Stamp known,std::stop_token stop) {
        uint64_t seen=0;
        std::weak_ptr<const entities::ImportContext::Catalog> observed;
        assets::WatchList files;
        auto scan=[&] {
            if(!monitor)return false;
            const auto current=active.load(std::memory_order_acquire);
            if(observed.owner_before(current)||current.owner_before(observed)) {
                observed=current;
                files=current?current->files:assets::WatchList{};
            }
            return files.poll();
        };
        while(!stop.stop_requested()) {
            std::optional<Retired> released;
            {
                std::unique_lock lock(wakeMutex);
                auto changed=[&]{return requested.load()!=seen||disposal.has_value();};
                if(monitor)wake.wait_for(lock,stop,interval,changed);
                else wake.wait(lock,stop,changed);
                if(disposal){
                    released.emplace(std::move(*disposal));
                    disposal.reset();
                }
            }
            // Destruction of a large decoded JSON tree can take a frame.
            // No publication lock, asset lock or file I/O spans this work.
            if(released){
                released.reset();
                disposed.fetch_add(1,std::memory_order_release);
                if(requested.load()==seen)continue;
            }
            if(stop.stop_requested())return;
            auto revision=requested.load();
            const auto before=stamp(path);
            const bool assetsChanged=scan();
            if(seen==revision) {
                if(!before||(!assetsChanged&&before==known))continue;
                revision=++requested;
            }
            seen=revision;
            known=before;
            Reply prepared;
            prepared.revision=revision;
            try {
                auto src=read(revision,stop);
                if(!src)continue;
                if(before&&stamp(path)!=before)throw std::runtime_error("Program replaced while reading");
                if(parallel)prepared.raw=std::move(src);
                else{
                    // Use the reader for zero-worker projects or cold device
                    // handoffs. No second decode or borrowed renderer state.
                    auto& result=prepared.prepared.emplace(parse(*src,false,stop));
                    if(preflight){
                        if(!negotiate(result.program,revision,known,stop))continue;
                        result.finish=Clock::now();
                    }
                }
            } catch(...) {
                prepared.prepared.reset(); // failed preflight may own a complete imported cast
                prepared.error=std::current_exception();
            }
            if(stop.stop_requested()||revision!=requested.load())continue;
            {
                std::lock_guard guard(mailbox);
                std::swap(reply,prepared);
                ready.store(true,std::memory_order_release);
            }
        }
    }
public:
    ProgramReload(fs::path ir,Stamp initial,bool watch,Jobs& pool,
                  std::chrono::milliseconds period=defaultPeriod,
                  std::optional<entities::ImportContext> imports={},Probe probe={}):
        path(std::move(ir)),monitor(watch),parallel(pool.count()!=0&&!probe),interval(period),jobs(pool),
        preflight(std::move(probe)),
        roots(std::move(imports)),active(roots?std::exchange(roots->assets,{}):nullptr),
        reader([this,initial](std::stop_token stop){observe(initial,stop);}) {}
    ~ProgramReload() {
        if(decoding)decoding->cancel();
        reader.request_stop();
    }

    // A manual reload wakes the reader even if the timestamp is unchanged.
    uint64_t request() {
        std::lock_guard lock(wakeMutex);
        auto n=++requested;
        wake.notify_one();
        return n;
    }
    void published(std::shared_ptr<const entities::ImportContext::Catalog> latest) noexcept {
        if(roots||monitor)active.store(std::move(latest),std::memory_order_release);
    }
    // Publish before handing the last owner of the previous catalog to
    // the reader. Device objects never enter this bounded mailbox.
    // A graph-only edit also leaves a fully imported CPU scene unused.
    // Move its ownership with the old document, retaining only the report.
    void retire(Prepared& old,std::shared_ptr<const entities::ImportContext::Catalog> latest={}){
        if(retained)throw std::logic_error("Repeated program retirement without poll");
        auto prior=latest?active.exchange(std::move(latest),std::memory_order_acq_rel):nullptr;
        retained.emplace(std::move(old.program),std::move(old.sequence),std::move(old.candidate),std::move(prior));
        handoff();
    }
    uint64_t retries() const {return openRetries.load(std::memory_order_relaxed);}
    uint64_t retirements() const {return disposed.load(std::memory_order_acquire);}
    uint64_t revision() const {return requested.load();}
    uint64_t waitingInputs() const {return awaiting.load(std::memory_order_acquire);}
    uint64_t backpressure() const {return blocked;}
    uint64_t submissions() const {return submitted;}
    std::optional<Prepared> poll() {
        if(!handoff()){++blocked;return {};}
        if(decoding) {
            if(decoding->generation()!=revision()) {
                decoding->cancel();
                // A parser or mesh importer can be inside an indivisible
                // operation. Keep its ticket until it exits. New saves
                // coalesce in the mailbox without admitting extra imports.
                if(!decoding->ready())return {};
                decoding.reset();
            } else if(decoding->ready()) {
                auto ticket=std::move(*decoding);
                decoding.reset();
                auto result=ticket.take(ticket.generation());
                if(result.revision==revision())return result;
            } else return {};
        }
        if(ready.load(std::memory_order_acquire)) {
            Reply incoming;
            {
                std::unique_lock lock(mailbox,std::try_to_lock);
                if(!lock)return {};
                std::swap(incoming,reply);
                ready.store(false,std::memory_order_release);
            }
            waiting.reset();
            if(incoming.revision!=revision())return {};
            if(incoming.error)std::rethrow_exception(incoming.error);
            if(incoming.prepared)return std::move(incoming.prepared);
            waiting=std::move(incoming.raw);
        }
        if(waiting) {
            if(waiting->revision!=revision()){waiting.reset();return {};}
            decoding=jobs.trySubmit(waiting->revision,[input=waiting](std::stop_token stop) {
                return parse(*input,true,stop);
            });
            if(decoding){waiting.reset();++submitted;}
            else ++blocked; // retry without waiting if saturated
        }
        return {};
    }
};
} // namespace studio
