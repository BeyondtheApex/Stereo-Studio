#pragma once
#include "RenderProgram.hpp"
#include "assets/Inputs.hpp"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace studio::host {
// The reader never owns the live application, an activated publisher or a
// device. Only the playback thread may adopt source and session generations.
class RenderReload final {
public:
    struct Candidate {
        uint64_t revision{};
        std::optional<render::Session::Prepared> program;
        std::optional<RenderProgram> checked;
        std::exception_ptr error;
        assets::WatchList inputs;
    };
    RenderReload(const Options&,const RenderProgram&);
    RenderReload(const RenderReload&)=delete;
    std::optional<Candidate> take();
    bool current(uint64_t revision)const{return requested.load()==revision;}
    void accepted(assets::WatchList);
    static assets::WatchList watch(const Options&,const RenderProgram&);
private:
    std::atomic<uint64_t> requested{};
    std::mutex mailbox;
    std::condition_variable_any changed;
    std::optional<Candidate> pending;
    std::optional<assets::WatchList> active;
    std::atomic<bool> ready{};
    std::jthread reader;
};
}
