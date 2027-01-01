#include "Internal.hpp"
#include "Sensor.hpp"

#include <algorithm>
#include <bit>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace studio {
std::string photo::shutterJson(const CaptureShutter& shutter) {
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << std::setprecision(17) << "{\"exposureIndex\":" << shutter.exposureIndex
      << ",\"openSeconds\":" << shutter.openSeconds << ",\"closeSeconds\":" << shutter.closeSeconds
      << ",\"taps\":[";
    bool first=true;
    for(const auto& tap:shutter.taps) {
        if(!first) s << ',';
        first=false;
        s << "{\"frame\":" << tap.frame << ",\"version\":" << tap.version << ",\"tick\":" << tap.tick
          << ",\"seconds\":" << tap.seconds << ",\"animationSeconds\":" << tap.animationSeconds
          << ",\"weight\":" << tap.weight << '}';
    }
    s << "]}";
    return s.str();
}

namespace {
namespace fs = std::filesystem;
using photo::Clock;

double ms(Clock::duration elapsed) {
    return std::chrono::duration<double, std::milli>(elapsed).count();
}

std::string quotedText(std::string_view text) {
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << '"';
    for(unsigned char c : text) {
        if(c == '"' || c == '\\') {
            s << '\\' << c;
        } else if(c < 32 || c >= 127) {
            // Localized system errors may be ANSI. Keep the JSON journal valid UTF-8.
            s << "\\u00" << std::hex << std::setw(2) << std::setfill('0') << unsigned(c);
        } else {
            s << c;
        }
    }
    s << '"';
    return s.str();
}

fs::path newTake(fs::path root) {
    if(root.empty()) throw std::invalid_argument("capture directory must not be empty");
    root = fs::absolute(root);
    fs::create_directories(root);
    const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const std::string prefix = "take-" + std::to_string(stamp) + "-";
    for(unsigned i=0;i<4096;i++) {
        auto path = root / (prefix+std::to_string(i));
        if(fs::create_directory(path)) return path;
    }
    throw std::runtime_error("cannot allocate a unique capture take");
}

struct Layout {
    std::size_t tightRow{}, sourceRow{}, sourceLayer{}, rgbaElements{}, bytes{};
    std::span<const float> depth;
};

const char* shutterIssue(const CaptureShutter& shutter) {
    if(!std::isfinite(shutter.openSeconds) || !std::isfinite(shutter.closeSeconds)
       || shutter.closeSeconds<=shutter.openSeconds || !std::isfinite(shutter.closeSeconds-shutter.openSeconds))
        return "invalid shutter interval";
    if(shutter.taps.empty() || shutter.taps.size()>128) return "shutter needs 1..128 taps";
    // Actual times may be clamped to a cut or recording boundary and merged.
    const CaptureTap* previous=nullptr;
    double sum=0;
    for(const auto& tap:shutter.taps) {
        if(!std::isfinite(tap.seconds) || !std::isfinite(tap.animationSeconds))
            return "non-finite shutter tap time";
        if(!std::isfinite(tap.weight) || tap.weight<=0) return "invalid shutter tap weight";
        if(previous && (tap.seconds<=previous->seconds || tap.frame<=previous->frame || tap.tick<previous->tick))
            return "shutter taps out of order or not merged";
        previous=&tap;
        sum+=tap.weight;
    }
    return std::abs(sum-1.)<=1.e-6 ? nullptr : "shutter tap weights must sum to one";
}

const char* validate(const CaptureFrame& f, Layout& l, const CaptureConfig& cfg) {
    static_assert(sizeof(std::size_t)>=8, "64-bit builds required");
    if(!std::isfinite(f.timeSeconds)) return "non-finite sample time";
    for(const auto& value:{f.timing.inputSeconds,f.timing.animationSeconds,f.timing.simulationSeconds,
                           f.timing.displaySeconds,f.timing.sampleSeconds})
        if(value && !std::isfinite(*value)) return "non-finite camera timing";
    if(const auto issue=photo::sensorIssue(f.outputs.sensor); !issue.empty()) return issue.data();
    if(f.width==0 || f.height==0 || f.width>32768 || f.height>32768) return "unsupported image dimensions";
    if((f.layers!=1 && f.layers!=2) || (f.layers==1 && !*photo::eyeName(f,0)))
        return "invalid layer count or eye";
    auto& o = f.outputs;
    if(!o.exr && !o.dng && !o.preview) return "no output format selected";
    if(!std::isfinite(o.exposureEV) || std::abs(o.exposureEV)>32.f) return "exposure is outside +/-32 EV";
    if(o.bits<8 || o.bits>16 || o.blackLevel>=photo::whiteLevel(o) ||
       photo::whiteLevel(o) >= (1u << o.bits)) return "inconsistent quantization and black/white levels";
    if(o.dng && (f.width<2 || f.height<2)) return "CFA requires at least 2x2 pixels";
    if(!*photo::cfaName(o.cfa)) return "unknown Bayer arrangement";
    if(!std::isfinite(o.readNoise) || o.readNoise<0 || o.readNoise>65535) return "invalid read noise";
    for(float gain : o.gain)
        if(!std::isfinite(gain) || gain<0.01f || gain>16.f) return "gain must be in [0.01,16]";
    const std::size_t pixels = std::size_t(f.width)*f.height*f.layers;
    const auto& vk=f.vulkanDepth;
    if(!vk.samples.empty()) {
        if(!f.depthMeters.empty()) return "ambiguous depth source";
        auto valid=[](float n,float z){
            return n>0 && z>n && std::isfinite(z) && n*z>0 && z-(z-n)>0 &&
                   std::isfinite(n*z/(z-(z-n)));
        };
        if(!valid(vk.nearPlane,vk.farPlane) ||
           (vk.second && (f.layers!=2 || !valid(vk.second->nearPlane,vk.second->farPlane))))
            return "invalid Vulkan depth projection";
    }
    l.depth=vk.samples.empty()?f.depthMeters:vk.samples;
    if(!l.depth.empty() && (!o.exr || l.depth.size()!=pixels))
        return "Z must cover every layer of an EXR";
    l.rgbaElements = pixels*4;
    l.bytes = 2*l.rgbaElements + l.depth.size_bytes();
    if(l.bytes>cfg.maxQueuedBytes) return "snapshot exceeds queue byte budget";
    l.tightRow = std::size_t(f.width)*8;
    const auto size=f.rgba.size_bytes();
    l.sourceRow = f.rowStrideBytes ? f.rowStrideBytes : l.tightRow;
    if((l.sourceRow & 1u) || l.sourceRow < l.tightRow || l.sourceRow > size ||
       l.sourceRow > std::numeric_limits<std::size_t>::max()/f.height) return "invalid RGBA16F row stride";
    const auto tail=l.sourceRow*(f.height-1)+l.tightRow;
    l.sourceLayer = f.layerStrideBytes ? f.layerStrideBytes : l.sourceRow*f.height;
    if(tail>size || (l.sourceLayer & 1u) ||
       (f.layers==2 && (l.sourceLayer<tail || l.sourceLayer>size-tail)))
        return "incomplete or overlapping RGBA16F layers";
    return nullptr;
}

struct Payload {
    std::unique_ptr<std::uint16_t[]> color;
    std::unique_ptr<float[]> depth;
    std::size_t bytes{};
};

void ownCopy(CaptureFrame& dst, Payload& storage, const CaptureFrame& src, const Layout& l) {
    if(!storage.color) storage.color=std::make_unique_for_overwrite<std::uint16_t[]>(l.rgbaElements);
    storage.bytes = l.bytes;
    if(l.sourceRow==l.tightRow && (src.layers==1 || l.sourceLayer==l.tightRow*src.height)) {
        std::memcpy(storage.color.get(), src.rgba.data(), l.rgbaElements*2);
    } else {
        auto* to=storage.color.get();
        for(unsigned eye=0;eye<src.layers;++eye) {
            auto* from=src.rgba.data()+(l.sourceLayer/2)*eye;
            for(unsigned y=0;y<src.height;++y) {
                std::memcpy(to,from+y*(l.sourceRow/2),l.tightRow);
                to+=l.tightRow/2;
            }
        }
    }
    dst.rgba={storage.color.get(),l.rgbaElements};
    dst.rowStrideBytes = dst.layerStrideBytes = 0;
    if(!l.depth.empty()) {
        if(!storage.depth) storage.depth=std::make_unique_for_overwrite<float[]>(l.depth.size());
        std::memcpy(storage.depth.get(),l.depth.data(),l.depth.size_bytes());
        auto& target=src.vulkanDepth.samples.empty()?dst.depthMeters:dst.vulkanDepth.samples;
        target={storage.depth.get(),l.depth.size()};
    }
}

enum class State { Queued, Written, Failed, Cancelled, Dropped, Invalid, Gaps };

struct Entry {
    CaptureFrame frame;
    Clock::time_point submitted,admitted{};
    State state{State::Queued};
    std::uint64_t index{}, count{1}, lastID{}, drops{}, invalids{};
    Payload payload;
    std::unique_ptr<CaptureReadback> readback;
    std::string detail;
    std::string bundle;
    std::uint64_t diskBytes{};
    photo::FrameInfo info;
    double copyMs{}, queueMs{}, writeMs{}, latencyMs{};

    // Copy bounded scalar metadata first. A malformed tap count must never
    // allocate memory in the writer, even for a rejected submission.
    explicit Entry(const CaptureFrame& f = {}) :
        frame{.id=f.id,.version=f.version,.timeSeconds=f.timeSeconds,.width=f.width,.height=f.height,
              .layers=f.layers,.eye=f.eye,.rgba={},.outputs=f.outputs,.depthMeters={},.timing=f.timing,
              .vulkanDepth={{},f.vulkanDepth.nearPlane,f.vulkanDepth.farPlane,f.vulkanDepth.second}},
        submitted(Clock::now()),lastID(f.id) {}
};

const char* stateName(State s) {
    switch(s) {
    case State::Written: return "written";
    case State::Failed: return "failed";
    case State::Cancelled: return "cancelled";
    case State::Dropped: return "dropped";
    case State::Invalid: return "invalid";
    case State::Gaps: return "gaps";
    default: return "queued";
    }
}

std::string describe(const Entry& e) {
    auto& f=e.frame;
    auto& o=f.outputs;
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << std::setprecision(17) << "{\"index\":" << e.index << ",\"frame\":" << f.id
      << ",\"version\":" << f.version << ",\"timeSeconds\":";
    if(std::isfinite(f.timeSeconds)) s << f.timeSeconds;
    else s << "null";
    const auto& clock=f.timing;
    s << ",\"timing\":{\"sampleSeconds\":";
    const auto sample=clock.sampleSeconds.value_or(f.timeSeconds);
    if(std::isfinite(sample)) s << sample;
    else s << "null";
    auto seconds=[&](const char* name,std::optional<double> value) {
        if(value && std::isfinite(*value)) s << ",\"" << name << "\":" << *value;
    };
    seconds("inputSeconds",clock.inputSeconds);
    seconds("animationSeconds",clock.animationSeconds);
    seconds("simulationSeconds",clock.simulationSeconds);
    seconds("displaySeconds",clock.displaySeconds);
    if(clock.physicsTick) s << ",\"physicsTick\":" << *clock.physicsTick;
    if(clock.predictedDisplayNs) s << ",\"predictedDisplayNs\":" << *clock.predictedDisplayNs;
    s << '}';
    if(f.shutter) s << ",\"shutter\":" << photo::shutterJson(*f.shutter);
    s << ",\"width\":" << f.width << ",\"height\":" << f.height << ",\"layers\":" << f.layers
      << ",\"status\":\"" << stateName(e.state) << '"';
    if(e.state==State::Gaps)
        s << ",\"count\":" << e.count << ",\"lastFrame\":" << e.lastID
          << ",\"dropped\":" << e.drops << ",\"invalid\":" << e.invalids;
    if(!e.detail.empty()) s << ",\"reason\":" << quotedText(e.detail);
    if(e.state==State::Written) {
        s << ",\"path\":\"" << e.bundle << "\",\"files\":[";
        bool comma=false;
        auto file=[&](const std::string& name) {
            if(comma) s << ',';
            comma=true;
            s << '"' << name << '"';
        };
        if(o.exr) file("linear.exr");
        for(unsigned i=0;i<f.layers;i++) {
            std::string v=photo::eyeName(f,i);
            if(o.dng) file(v+".dng");
            if(o.preview) file(v+".png");
        }
        s << "],\"eyes\":[";
        for(unsigned i=0;i<f.layers;i++) s << (i?",\"":"\"") << photo::eyeName(f,i) << '"';
        s << "],\"source\":\"scene-linear sRGB D65 RGBA16F\",\"depthMeters\":" << (f.depthMeters.empty()?"false":"true")
          << ",\"syntheticDng\":" << (o.dng?"true":"false")
          << ",\"exposureEV\":" << o.exposureEV << ",\"cfa\":\"" << photo::cfaName(o.cfa)
          << "\",\"bits\":" << o.bits << ",\"blackLevel\":" << o.blackLevel
          << ",\"whiteLevel\":" << photo::whiteLevel(o) << ",\"gain\":[" << o.gain[0] << ',' << o.gain[1] << ',' << o.gain[2]
          << "],\"readNoise\":" << o.readNoise << ",\"seed\":" << o.seed
          << ",\"nonFiniteSamples\":" << e.info.nonFinite << ",\"invalidDepth\":" << e.info.invalidDepth
          << ",\"imageBytes\":" << e.diskBytes << ",\"admissionMs\":" << ms(e.admitted-e.submitted)
          << ",\"copyMs\":" << e.copyMs << ",\"queueMs\":" << e.queueMs
          << ",\"writeMs\":" << e.writeMs << ",\"latencyMs\":" << e.latencyMs;
        if(o.sensor!=CaptureSensor{}) {
            const auto& sensor=o.sensor;
            s << ",\"sensor\":{\"response\":[";
            for(std::size_t i=0;i<sensor.response.size();++i) s << (i?",":"") << sensor.response[i];
            s << "],\"fullWellElectrons\":" << sensor.fullWellElectrons
              << ",\"shotNoise\":" << (sensor.shotNoise?"true":"false")
              << ",\"iso\":" << sensor.iso << ",\"exposureSeconds\":" << sensor.exposureSeconds
              << ",\"fNumber\":" << sensor.fNumber << ",\"focalLengthMm\":" << sensor.focalLengthMm
              << ",\"model\":\"linear-rgb-v1\"}";
        }
    }
    s << '}';
    return s.str();
}

// The writer owns the only mutable copy. Finish the conversion before forking
// any encode task, so the EXR writer sees a complete axial Z plane.
void linearizePlane(Entry& e,float* depth,std::size_t count,CaptureClip clip) {
    const float far=clip.farPlane,range=far-clip.nearPlane,product=far*clip.nearPlane;
    std::size_t i=0;
#if defined(_M_X64) || defined(__SSE2__)
    const auto exponent=_mm_set1_epi32(0x7f800000);
    const auto zero=_mm_setzero_ps(),one=_mm_set1_ps(1.f);
    const auto z=_mm_set1_ps(far),delta=_mm_set1_ps(range),nz=_mm_set1_ps(product);
    for(;i+4<=count;i+=4) {
        const auto raw=_mm_loadu_ps(depth+i);
        const auto nonfinite=_mm_castsi128_ps(_mm_cmpeq_epi32(
            _mm_and_si128(_mm_castps_si128(raw),exponent),exponent));
        const auto finite=_mm_andnot_ps(nonfinite,raw);
        const auto outside=_mm_or_ps(_mm_cmplt_ps(finite,zero),_mm_cmpgt_ps(finite,one));
        const auto reject=_mm_or_ps(nonfinite,outside);
        if(_mm_movemask_ps(reject)) {
            e.info.nonFinite+=std::popcount(unsigned(_mm_movemask_ps(nonfinite)));
            e.info.invalidDepth+=std::popcount(unsigned(_mm_movemask_ps(outside)));
        }
        const auto d=_mm_andnot_ps(reject,raw);
        const auto metres=_mm_div_ps(nz,_mm_sub_ps(z,_mm_mul_ps(d,delta)));
        _mm_storeu_ps(depth+i,_mm_andnot_ps(reject,metres));
    }
#endif
    for(;i<count;i++) {
        const auto raw=depth[i];
        if(!std::isfinite(raw)) {depth[i]=0; ++e.info.nonFinite;}
        else if(raw<0 || raw>1) {depth[i]=0; ++e.info.invalidDepth;}
        else depth[i]=product/(far-raw*range);
    }
}

void linearizeDepth(Entry& e) {
    auto& vk=e.frame.vulkanDepth;
    auto* depth=e.readback?e.readback->depth.data():e.payload.depth.get();
    const auto count=vk.samples.size();
    const auto first=vk.second?count/2:count;
    linearizePlane(e,depth,first,{vk.nearPlane,vk.farPlane});
    if(vk.second)linearizePlane(e,depth+first,first,*vk.second);
    e.frame.depthMeters={depth,count};
    vk={};
}

void sanitize(Entry& e) {
    // Preserve all finite HDR and negative samples, including signed zero and half subnormals.
    auto* color=e.readback?e.readback->rgba.data():e.payload.color.get();
    std::size_t offset=0;
#if defined(_M_X64) || defined(__SSE2__)
    // All exponents set identifies only half infinities and NaNs.
    const auto mask=_mm_set1_epi16(0x7c00);
    for(;offset+8<=e.frame.rgba.size();offset+=8) {
        auto* ptr=reinterpret_cast<__m128i*>(color+offset);
        const auto v=_mm_loadu_si128(ptr);
        const auto bad=_mm_cmpeq_epi16(_mm_and_si128(v,mask),mask);
        if(const auto hits=unsigned(_mm_movemask_epi8(bad))) {
            _mm_storeu_si128(ptr,_mm_andnot_si128(bad,v));
            e.info.nonFinite+=std::popcount(hits)/2;
        }
    }
#endif
    for(;offset<e.frame.rgba.size();offset++) {
        if((color[offset]&0x7c00)==0x7c00) {
            color[offset]=0;
            ++e.info.nonFinite;
        }
    }
    if(!e.frame.vulkanDepth.samples.empty()) return linearizeDepth(e);
    auto* depth=e.payload.depth.get();
    std::size_t i=0;
#if defined(_M_X64) || defined(__SSE2__)
    const auto exponent=_mm_set1_epi32(0x7f800000);
    const auto minusZero=_mm_set1_epi32(std::numeric_limits<int>::min());
    for(;i+4<=e.frame.depthMeters.size();i+=4) {
        const auto v=_mm_castps_si128(_mm_loadu_ps(depth+i));
        const auto bad=_mm_cmpeq_epi32(_mm_and_si128(v,exponent),exponent);
        const auto negative=_mm_andnot_si128(_mm_cmpeq_epi32(v,minusZero),_mm_srai_epi32(v,31));
        const auto reject=_mm_or_si128(bad,negative);
        if(const auto bits=unsigned(_mm_movemask_ps(_mm_castsi128_ps(reject)))) {
            const auto invalid=unsigned(_mm_movemask_ps(_mm_castsi128_ps(bad)));
            e.info.nonFinite+=std::popcount(invalid);
            e.info.invalidDepth+=std::popcount(bits^invalid);
            _mm_storeu_ps(depth+i,_mm_castsi128_ps(_mm_andnot_si128(reject,v)));
        }
    }
#endif
    for(;i<e.frame.depthMeters.size();i++) {
        if(!std::isfinite(depth[i])) {
            depth[i]=0;
            ++e.info.nonFinite;
        } else if(depth[i]<0) {
            depth[i]=0;
            ++e.info.invalidDepth;
        }
    }
}

void discardStage(const fs::path& directory) noexcept {
    std::error_code ec;
    for(auto name:{"linear.exr","left.dng","right.dng","mono.dng",
                   "left.png","right.png","mono.png","frame.json"}) fs::remove(directory/name,ec);
    fs::remove(directory,ec);
}

} // namespace

struct Capture::Impl {
    const CaptureConfig config;
    fs::path take;
    mutable std::mutex mutex;
    std::mutex producer;
    std::mutex finalizer;
    std::condition_variable changed;
    CaptureStats totals;
    std::deque<Entry> events;
    using Cache=std::array<Payload,3>;
    Cache idle{};
    std::size_t idleCount{};
    bool closed{};
    std::stop_source stop;
    std::ofstream manifest,delivery;
    std::thread worker;

    void prepareSnapshots() {
        const auto& w=config.warmup;
        if(!w.slots || (!w.width && !w.height)) return;
        if(!w.width || !w.height || w.width>32768 || w.height>32768 || (w.layers!=1 && w.layers!=2))
            throw std::invalid_argument("invalid capture warmup shape");
        const std::size_t pixels=std::size_t(w.width)*w.height*w.layers;
        const auto bytes=pixels*(w.depth?12u:8u);
        if(bytes>config.maxQueuedBytes)
            throw std::invalid_argument("one preallocated capture snapshot exceeds queue byte budget");
        const auto slots=std::min<std::size_t>({
            w.slots,config.queueDepth,idle.size(),config.maxQueuedBytes/bytes});
        for(;idleCount<slots;idleCount++) {
            // Value initialization touches pages up front. Camera captures created
            // interactively keep the lazy path and pay only for submitted frames.
            auto& spare=idle[idleCount];
            spare.color=std::make_unique<std::uint16_t[]>(pixels*4);
            if(w.depth) spare.depth=std::make_unique<float[]>(pixels);
            spare.bytes=bytes;
            totals.cachedBytes+=bytes;
        }
        totals.peakSnapshotBytes=totals.cachedBytes;
    }

    explicit Impl(CaptureConfig cfg): config(std::move(cfg)) {
        if(!config.queueDepth || !config.maxQueuedBytes ||
           (config.mode!=CaptureMode::Exact && config.mode!=CaptureMode::Realtime))
            throw std::invalid_argument("invalid capture queue configuration");
        prepareSnapshots();
        take=newTake(config.directory);
        manifest.open(take/"manifest.jsonl",std::ios::binary);
        if(!manifest) throw std::runtime_error("cannot open capture manifest.jsonl");
        if(!config.deliveryTrace.empty()){
            delivery.open(config.deliveryTrace,std::ios::binary);
            if(!delivery)throw std::runtime_error("cannot open output delivery trace");
            delivery<<"index,count,frame,last_frame,version,tick,status,submitted_ns,admitted_ns,"
                       "writer_start_ns,completed_ns,bytes\n";
        }
        worker=std::thread([this] { consume(); });
    }

    // Called under the state lock. Metadata has a separate small cap, independent of image size.
    CaptureResult gap(Entry& e, const char* reason, bool invalid=false) {
        e.state=invalid?State::Invalid:State::Dropped;
        e.detail=reason;
        if(invalid) {
            ++totals.invalid;
            totals.lastError="frame "+std::to_string(e.frame.id)+": "+reason;
        } else {
            totals.dropped+=e.count;
            if(e.count>1){
                e.state=State::Gaps;
                e.drops=e.count;
                e.frame.shutter.reset();
            }
        }
        if(events.size()>=256 && events.back().state!=State::Queued) {
            auto& group=events.back();
            if(group.state!=State::Gaps) {
                group.invalids=group.state==State::Invalid;
                group.drops=group.state==State::Dropped;
                group.state=State::Gaps;
                group.frame.shutter.reset(); // One window cannot describe a group of exposures.
                group.detail="metadata pressure; contiguous gap indices grouped";
            }
            group.invalids+=invalid;
            group.drops+=invalid?0:e.count;
            group.count+=e.count;
            group.lastID=e.lastID;
        } else {
            events.push_back(std::move(e));
        }
        changed.notify_all();
        return invalid?CaptureResult::Invalid:CaptureResult::Dropped;
    }

    // Reuse snapshots only when the byte count and plane set both match. A color-only
    // image can have the same total size as a smaller color+Z image. Never alias those.
    void borrow(Payload& payload,const Layout& layout,bool depth,Cache& evicted,bool external) {
        if(!external)for(auto& spare:idle) {
            if(spare.color && spare.bytes==layout.bytes && bool(spare.depth)==depth) {
                totals.cachedBytes-=spare.bytes;
                --idleCount;
                payload=std::move(spare);
                ++totals.reusedSnapshots;
                return;
            }
        }
        for(std::size_t i=0;i<idle.size();++i) {
            if(totals.pending+idleCount<config.queueDepth &&
               totals.cachedBytes<=config.maxQueuedBytes-totals.pendingBytes-layout.bytes) break;
            if(idle[i].color) {
                totals.cachedBytes-=idle[i].bytes;
                --idleCount;
                evicted[i]=std::move(idle[i]);
            }
        }
    }

    void recycle(Payload& payload) {
        if(!closed) for(auto& spare:idle) {
            if(spare.color) continue;
            totals.cachedBytes+=payload.bytes;
            ++idleCount;
            spare=std::move(payload);
            return;
        }
        payload={};
    }

    CaptureResult submit(const CaptureFrame& input, bool missed=false,
                         std::unique_ptr<CaptureReadback> slot={},std::uint64_t count=1,
                         std::uint64_t lastID=0) {
        std::unique_lock serial(producer);
        Entry entry(input);
        Layout layout;
        const char* error=nullptr;
        if(slot) {
            entry.frame.rgba=slot->rgba;
            entry.frame.vulkanDepth.samples=slot->depth;
            if(!input.rgba.empty() || !input.depthMeters.empty() || !input.vulkanDepth.samples.empty()
               || input.rowStrideBytes || input.layerStrideBytes)
                error="readback requires metadata without source pixels or strides";
        }
        if(!error && !missed)error=validate(slot?entry.frame:input,layout,config);
        if(!error && slot && slot->rgba.size()!=layout.rgbaElements)
            error="readback requires a tightly packed color span";
        if(input.shutter && !error) {
            error=shutterIssue(*input.shutter);
            if(!error) {
                try {entry.frame.shutter=input.shutter;}
                catch(const std::bad_alloc&) {error="cannot allocate shutter snapshot";}
            }
        }
        std::unique_lock lock(mutex);
        auto room=[&] { return totals.pending<config.queueDepth && layout.bytes<=config.maxQueuedBytes-totals.pendingBytes; };
        if(!error && !missed && config.mode==CaptureMode::Exact) changed.wait(lock,[&]{ return closed || room(); });
        if(closed) return CaptureResult::Closed;
        entry.index=totals.submitted++;
        if(missed) {
            totals.skippedReadbacks+=count;
            totals.submitted+=count-1;
            entry.count=count;
            if(count>1)entry.lastID=lastID;
            return gap(entry,"upstream readback unavailable");
        }
        if(error) return gap(entry,error,true);
        if(!room()) return gap(entry,"capture queue is full");
        Cache evicted{};
        borrow(entry.payload,layout,!layout.depth.empty(),evicted,bool(slot));
        ++totals.pending;
        totals.pendingBytes+=layout.bytes;
        totals.peakSnapshotBytes=std::max(totals.peakSnapshotBytes,totals.pendingBytes+totals.cachedBytes);
        totals.peakPending=std::max(totals.peakPending,totals.pending);
        totals.peakPendingBytes=std::max(totals.peakPendingBytes,totals.pendingBytes);
        // Never hold the state mutex across a frame copy or file operation.
        lock.unlock();
        const auto copying=Clock::now();
        evicted={};
        try {
            if(slot) {
                entry.readback=std::move(slot);
                entry.payload.bytes=layout.bytes;
            } else {
                ownCopy(entry.frame,entry.payload,input,layout);
                entry.copyMs=ms(Clock::now()-copying);
            }
        } catch(const std::bad_alloc&) {
            entry.payload={};
            lock.lock();
            --totals.pending;
            totals.pendingBytes-=layout.bytes;
            return gap(entry,"cannot allocate frame snapshot",true);
        }
        lock.lock();
        ++totals.accepted;
        if(entry.readback) {
            ++totals.readbackHandoffs;
            totals.readbackBytes+=layout.bytes;
        }
        entry.admitted=Clock::now();
        events.push_back(std::move(entry));
        changed.notify_all();
        return CaptureResult::Accepted;
    }

    void write(Entry& entry,photo::EncodeWorkers& workers) {
        std::ostringstream s;
        s.imbue(std::locale::classic());
        s << 'f' << std::setw(8) << std::setfill('0') << entry.index << '_' << entry.frame.id;
        entry.bundle=s.str();
        const auto staging = take/("."+entry.bundle+".pending");
        const auto target = take/entry.bundle;
        if(!fs::create_directory(staging)) throw std::runtime_error("frame staging directory exists");
        try {
            photo::Progress progress{stop.get_token(),config.bytesPerSecond,Clock::now()};
            entry.queueMs=ms(progress.begin-entry.admitted);
            sanitize(entry);
            photo::encode(staging,entry.frame,progress,config.parallelOutputs ? &workers : nullptr);
            entry.diskBytes=progress.bytes;
            entry.state=State::Written;
            const auto encoded=Clock::now();
            entry.writeMs=ms(encoded-progress.begin);
            entry.latencyMs=ms(encoded-entry.submitted);
            std::ofstream sidecar(staging/"frame.json",std::ios::binary);
            sidecar << describe(entry) << '\n';
            sidecar.close();
            if(!sidecar) throw std::runtime_error("failed writing frame.json");
            if(stop.stop_requested()) throw photo::Cancelled{};
            if(fs::exists(target)) throw std::runtime_error("refusing to overwrite an existing frame");
            fs::rename(staging,target);
        } catch(...) {
            discardStage(staging);
            throw;
        }
    }

    void consume() {
        photo::EncodeWorkers workers;
        while(true) {
            Entry entry;
            {
                std::unique_lock lock(mutex);
                changed.wait(lock,[&]{ return !events.empty() || (closed && totals.pending==0); });
                if(events.empty()) break;
                entry=std::move(events.front());
                events.pop_front();
            }
            const bool payload=entry.state==State::Queued;
            const auto began=delivery.is_open()?Clock::now():Clock::time_point{};
            if(payload) {
                try {
                    if(stop.stop_requested()) throw photo::Cancelled{};
                    write(entry,workers);
                } catch(const photo::Cancelled&) {
                    entry.state=State::Cancelled;
                    entry.detail="cancelled before publication";
                } catch(const std::exception& err) {
                    entry.state=State::Failed;
                    entry.detail="frame "+std::to_string(entry.frame.id)+" ("+entry.bundle+"): "+err.what();
                } catch(...) {
                    entry.state=State::Failed;
                    entry.detail="unknown capture failure";
                }
            }
            const auto bytes=entry.payload.bytes;
            manifest << describe(entry) << '\n';
            manifest.flush();
            if(delivery.is_open()){
                // Final bundle rename plus flushed manifest. This is a host
                // acknowledgement, not a display or storage hardware fence.
                const auto completed=Clock::now();
                auto ns=[](auto t){
                    return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
                };
                delivery<<entry.index<<','<<entry.count<<','<<entry.frame.id<<','<<entry.lastID
                        <<','<<entry.frame.version<<',';
                if(entry.frame.timing.physicsTick)delivery<<*entry.frame.timing.physicsTick;
                delivery<<','<<stateName(entry.state)<<','<<ns(entry.submitted)<<','<<ns(entry.admitted)
                        <<','<<ns(began)<<','<<ns(completed)<<','<<entry.diskBytes<<'\n';
            }
            // Slot release may wake a producer or call into external code.
            // Never run it under the queue lock or cache mapped pointers.
            entry.readback.reset();
            {
                std::lock_guard lock(mutex);
                if(payload) {
                    const auto& load=workers.stats();
                    totals.encodePlans=load.compiled;
                    totals.encodeDispatches=load.dispatches;
                    totals.encodeTasks=load.tasks;
                    totals.encodeWorkers=load.workers;
                    if(entry.payload.color)recycle(entry.payload);
                    --totals.pending;
                    totals.pendingBytes-=bytes;
                    if(entry.state==State::Written) {
                        ++totals.written;
                        totals.bytesWritten+=entry.diskBytes;
                        totals.nonFiniteSamples+=entry.info.nonFinite;
                        totals.lastWriteMs=entry.writeMs;
                        totals.lastLatencyMs=ms(Clock::now()-entry.submitted);
                    } else if(entry.state==State::Cancelled) {
                        ++totals.cancelled;
                    } else {
                        ++totals.failed;
                        totals.lastError=entry.detail;
                    }
                }
                if(!manifest) {
                    ++totals.manifestErrors;
                    totals.lastError="manifest.jsonl write failed at index "+std::to_string(entry.index);
                    closed=true;
                }
            }
            changed.notify_all();
        }
        manifest.close();
        if(delivery.is_open())delivery.close();
        std::lock_guard lock(mutex);
        if(!config.deliveryTrace.empty()&&!delivery){
            ++totals.manifestErrors;
            totals.lastError="output delivery trace write failed";
        }
        idle={};
        idleCount=0;
        totals.cachedBytes=0;
        if(!manifest && !totals.manifestErrors) {
            ++totals.manifestErrors;
            totals.lastError="manifest.jsonl close failed";
        }
    }

    void close() noexcept {
        {
            std::lock_guard lock(mutex);
            closed=true;
        }
        changed.notify_all();
    }

    void finish() {
        std::lock_guard lock(finalizer);
        close();
        if(worker.joinable()) worker.join();
    }
};

Capture::Capture(CaptureConfig cfg): p_(std::make_unique<Impl>(std::move(cfg))) {}
Capture::~Capture() { p_->finish(); }
CaptureResult Capture::submit(const CaptureFrame& frame) { return p_->submit(frame); }
ReadbackGate Capture::readbackGate(std::uint64_t bytes,std::uint64_t reservedBytes,
                                   std::size_t reservedFrames) const {
    std::lock_guard lock(p_->mutex);
    if(p_->closed)return ReadbackGate::Closed;
    const auto& config=p_->config;
    if(bytes>config.maxQueuedBytes)return ReadbackGate::Oversized;
    if(config.mode==CaptureMode::Exact)return ReadbackGate::Exact;
    const auto available=config.maxQueuedBytes-p_->totals.pendingBytes;
    if(p_->totals.pending>=config.queueDepth || reservedFrames>=config.queueDepth-p_->totals.pending ||
       bytes>available || reservedBytes>available-bytes)return ReadbackGate::Saturated;
    return ReadbackGate::Realtime;
}
CaptureResult Capture::submitReadback(const CaptureFrame& frame,std::unique_ptr<CaptureReadback> slot) {
    if(!slot)throw std::invalid_argument("missing capture readback owner");
    return p_->submit(frame,false,std::move(slot));
}
void Capture::skip(const CaptureFrame& frame) { p_->submit(frame,true); }
void Capture::skipRange(const CaptureFrame& first,std::uint64_t count,std::uint64_t lastID) {
    if(!count)throw std::invalid_argument("empty camera gap");
    p_->submit(first,true,{},count,lastID);
}
std::optional<CaptureProgress> Capture::tryProgress() const noexcept {
    std::unique_lock lock(p_->mutex,std::try_to_lock);
    if(!lock)return {};
    const auto& s=p_->totals;
    return CaptureProgress{s.written,s.dropped,s.failed+s.invalid+s.manifestErrors,s.pending};
}
CaptureStats Capture::stats() const {
    std::lock_guard lock(p_->mutex);
    return p_->totals;
}
const std::filesystem::path& Capture::directory() const noexcept { return p_->take; }
void Capture::finish() { p_->finish(); }
void Capture::cancel() noexcept { p_->close(); p_->stop.request_stop(); }

} // namespace studio
