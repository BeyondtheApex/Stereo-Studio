#include "Sequence.hpp"
#include "PngCodec.hpp"
#include "ColorTags.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace studio {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using U32 = std::uint32_t;
using U64 = std::uint64_t;
using Byte = std::uint8_t;

std::string display(const fs::path& file) {
    auto name=file.generic_u8string();
    return {reinterpret_cast<const char*>(name.data()),name.size()};
}

struct Slot {
    fs::path file;
    std::unique_ptr<Byte[]> pixels;
    std::size_t size{};
    U32 width{},height{},layers{};
    bool busy{};
};

// Both complete images are staged in the destination directory. Publish the left eye last
// so a consumer that looks for fNNNNNN.png never sees its unfinished right counterpart.
class Stage {
    fs::path folder;
    std::array<fs::path,2> temp;
    std::array<fs::path,2> final;
    U32 count;

    static void publishOne(const fs::path& from,const fs::path& to) {
#ifdef _WIN32
        if(!MoveFileW(from.c_str(),to.c_str())) {
            throw std::system_error(static_cast<int>(GetLastError()),std::system_category(),"publishing "+display(to));
        }
#else
        // Atomic no-replace publication on the same local filesystem.
        fs::create_hard_link(from,to);
#endif
    }
public:
    explicit Stage(const Slot& job) : count(job.layers) {
        final[0]=job.file;
        if(count==2) {
            final[1]=job.file;
            final[1].replace_filename(job.file.stem().concat("-right.png"));
        }
        auto parent=job.file.parent_path();
        if(!parent.empty()) fs::create_directories(parent);
        for(U32 i=0;i<count;++i)
            if(fs::exists(final[i])) throw std::runtime_error("refusing to overwrite "+display(final[i]));
        static std::atomic<U64> next{};
        do {
            folder=parent/(".sequence-"+std::to_string(Clock::now().time_since_epoch().count())+"-"+
                           std::to_string(next.fetch_add(1,std::memory_order_relaxed)));
            temp[0]=folder/"0";
            temp[1]=folder/"1";
        } while(!fs::create_directory(folder));
    }

    Stage(const Stage&)=delete;
    ~Stage() {
        std::error_code ec;
        for(U32 i=0;i<count;++i) fs::remove(temp[i],ec);
        fs::remove(folder,ec);
    }

    void write(U32 index,const std::vector<Byte>& encoded) const {
        std::ofstream out(temp[index],std::ios::binary);
        photo::TaggedPng{out}.write(encoded.data(),encoded.size());
        out.close();
        if(!out) throw std::runtime_error("failed to write "+display(final[index]));
    }

    void publish() const {
        if(count==2) publishOne(temp[1],final[1]);
        try {
            publishOne(temp[0],final[0]);
        } catch(...) {
            if(count==2) {
                std::error_code ec;
                fs::remove(final[1],ec);
            }
            throw;
        }
    }
};

U64 encode(const Slot& job,std::vector<Byte>& encoded) {
    Stage stage(job);
    U64 total=0;
    for(U32 i=0;i<job.layers;++i) {
        const Byte* layer=job.pixels.get()+std::size_t(i)*job.width*job.height*4;
        if(!fpng::fpng_encode_image_to_memory(layer,job.width,job.height,4,encoded))
            throw std::runtime_error("fpng could not encode layer "+std::to_string(i));
        stage.write(i,encoded);
        total+=encoded.size()+photo::srgbChunks.size();
    }
    stage.publish();
    return total;
}

} // namespace

struct SequenceWriter::Impl {
    explicit Impl(SequenceConfig conf) : config(conf) {
        if(!config.queueDepth || config.queueDepth>256 || !config.maxQueuedBytes ||
           !config.workers || config.workers>32)
            throw std::invalid_argument("SequenceWriter requires 1..256 slots, 1..32 workers and a byte budget");
        config.workers=std::min(config.workers,config.queueDepth);
        slots.resize(config.queueDepth);
        queue.reserve(config.queueDepth);
        workers.reserve(config.workers);
    }

    ~Impl() {
        {
            std::unique_lock lock(mutex);
            room.wait(lock,[&]{return !totals.pending;});
            if(reported!=totals.failed)
                std::fprintf(stderr,"SequenceWriter: %s\n",totals.lastError.c_str());
            closing=true;
        }
        work.notify_all();
        workers.clear();
    }

    SequenceConfig config;
    mutable std::mutex mutex;
    std::condition_variable work,room;
    std::vector<Slot> slots;
    std::vector<Slot*> queue;
    std::vector<std::jthread> workers;
    bool closing{};
    U64 resident{},reported{};
    SequenceStats totals;

    void worker() {
        std::vector<Byte> encoded;
        while(true) {
            Slot* job{};
            {
                std::unique_lock lock(mutex);
                work.wait(lock,[&]{return closing || !queue.empty();});
                if(closing) return;
                job=queue.front();
                queue.erase(queue.begin());
            }
            const auto start=Clock::now();
            std::string error;
            U64 bytes{};
            try {
                bytes=encode(*job,encoded);
            } catch(const std::exception& e) {
                error=display(job->file)+": "+e.what();
            } catch(...) {
                error=display(job->file)+": unknown encoding failure";
            }
            const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
            {
                std::lock_guard lock(mutex);
                if(error.empty()) {
                    ++totals.written;
                    totals.bytesWritten+=bytes;
                } else {
                    ++totals.failed;
                    totals.lastError=std::move(error);
                }
                totals.workerMs+=elapsed;
                --totals.pending;
                totals.pendingBytes-=job->size;
                job->busy=false;
            }
            room.notify_all();
        }
    }

    // Keep reusable allocations under the same limit even when the resolution changes.
    Slot& reserve(std::size_t bytes) {
        for(auto& s:slots)
            if(!s.busy && s.size==bytes) return s;
        auto& slot=*std::find_if(slots.begin(),slots.end(),[](const Slot& s){return !s.busy;});
        for(auto& s:slots) {
            if(!s.busy && (&s==&slot || resident>config.maxQueuedBytes-bytes)) {
                resident-=s.size;
                s.pixels.reset();
                s.size=0;
            }
        }
        slot.pixels=std::make_unique_for_overwrite<Byte[]>(bytes);
        resident+=bytes;
        slot.size=bytes;
        return slot;
    }

    bool submit(const fs::path& path,U32 width,U32 height,std::span<const Byte> input,U32 layers) {
        if(!width || !height || width>16384 || height>16384 || !layers || layers>2 ||
           !input.data() || input.size()!=U64(width)*height*layers*4)
            throw std::invalid_argument("SequenceWriter expects one or two tightly packed RGBA8 layers, up to 16384x16384");
        if(path.stem().empty() || (path.extension()!=".png" && path.extension()!=".PNG"))
            throw std::invalid_argument("SequenceWriter requires a .png output file");
        if(input.size()>config.maxQueuedBytes)
            throw std::invalid_argument("one sequence snapshot exceeds maxQueuedBytes");

        Slot* job{};
        {
            std::unique_lock lock(mutex);
            auto available=[&] {
                return totals.pending<config.queueDepth && totals.pendingBytes<=config.maxQueuedBytes-input.size();
            };
            if(config.mode==CaptureMode::Realtime && !available()) {
                ++totals.submitted;
                ++totals.dropped;
                return false;
            }
            room.wait(lock,available);
            if(workers.size()<config.workers && workers.size()<=totals.pending) {
                photo::initializePng();
                workers.emplace_back([this]{worker();});
            }
            job=&reserve(input.size());
            job->file=path;
            job->width=width;
            job->height=height;
            job->layers=layers;
            job->busy=true;
            ++totals.submitted;
            ++totals.pending;
            totals.pendingBytes+=job->size;
            totals.peakPending=std::max(totals.peakPending,totals.pending);
            totals.peakPendingBytes=std::max(totals.peakPendingBytes,totals.pendingBytes);
        }
        std::memcpy(job->pixels.get(),input.data(),input.size());
        {
            std::lock_guard lock(mutex);
            queue.push_back(job);
            ++totals.accepted;
        }
        work.notify_one();
        return true;
    }

    void flush() {
        std::unique_lock lock(mutex);
        room.wait(lock,[&]{return !totals.pending;});
        if(totals.failed!=reported) {
            const U64 count=totals.failed-reported;
            reported=totals.failed;
            throw std::runtime_error("SequenceWriter "+std::to_string(count)+" failed, last: "+totals.lastError);
        }
    }
};

SequenceWriter::SequenceWriter(SequenceConfig config) : p_(std::make_unique<Impl>(config)) {}
SequenceWriter::~SequenceWriter()=default;

bool SequenceWriter::submit(const fs::path& file,U32 width,U32 height,std::span<const Byte> input,U32 layers) {
    return p_->submit(file,width,height,input,layers);
}

SequenceStats SequenceWriter::stats() const {
    std::lock_guard lock(p_->mutex);
    return p_->totals;
}

void SequenceWriter::flush() { p_->flush(); }

} // namespace studio
