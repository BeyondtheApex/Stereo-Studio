#include "RecordingArchive.hpp"
#include "core/Digest.hpp"
#include <bit>
#include <cmath>
#include <cstring>

namespace studio {
namespace {
constexpr uint32_t magic=0x50435353; // SSCP, little endian
constexpr uint32_t version=1;
constexpr uint32_t maxSteps=65536;
constexpr uint32_t maxRows=65536;
constexpr auto trailer=sizeof(assets::Digest);

void check(bool value,const char* why){
    if(!value)throw std::invalid_argument(why);
}

struct Writer {
    std::vector<std::byte> bytes;
    void put(uint32_t x){
        check(bytes.size()<=maxSolverRecordingBytes-trailer-4,"Solver recording exceeds size limit");
        for(unsigned n=0;n<32;n+=8)bytes.push_back(std::byte((x>>n)&255u));
    }
    void put(uint64_t x){put(uint32_t(x));put(uint32_t(x>>32));}
    void put(float x){
        check(std::isfinite(x),"Non-finite solver recording scalar");
        put(std::bit_cast<uint32_t>(x));
    }
    void put(bool x){put(uint32_t(x));}
    void put(glm::vec2 v){put(v.x);put(v.y);}
    void put(glm::vec3 v){put(v.x);put(v.y);put(v.z);}
    void put(glm::vec4 v){put(v.x);put(v.y);put(v.z);put(v.w);}
    template<class... T> void operator()(const T&... fields){(put(fields),...);}
};
struct Reader {
    std::span<const std::byte> bytes;
    void get(uint32_t& x){
        check(bytes.size()>=4,"Truncated solver recording");
        x=0;
        for(unsigned n=0;n<4;++n)x|=uint32_t(bytes[n])<<(n*8);
        bytes=bytes.subspan(4);
    }
    void get(uint64_t& x){
        uint32_t lo,hi;
        get(lo);get(hi);
        x=(uint64_t(hi)<<32)|lo;
    }
    void get(float& x){
        uint32_t raw;
        get(raw);
        x=std::bit_cast<float>(raw);
        check(std::isfinite(x),"Non-finite solver recording scalar");
    }
    void get(bool& x){
        uint32_t raw;
        get(raw);
        check(raw<=1,"Invalid solver recording flag");
        x=raw!=0;
    }
    void get(glm::vec2& v){get(v.x);get(v.y);}
    void get(glm::vec3& v){get(v.x);get(v.y);get(v.z);}
    void get(glm::vec4& v){get(v.x);get(v.y);get(v.z);get(v.w);}
    template<class... T> void operator()(T&... fields){(get(fields),...);}
};

// Shared traversal fixes field order independently of C++ layout and packing.
void scene(auto& io,auto& c){
    io(c.fixedDt,c.enableTable,c.tableTop,c.tableCenter,c.tableHalfExtent,
       c.enableHand,c.handStart,c.handRadius,c.enableProp,c.propStart,c.propRadius);
    check(c.fixedDt>0&&c.tableHalfExtent.x>0&&c.tableHalfExtent.y>0&&
          c.handRadius>0&&c.propRadius>0,"Invalid solver recording dimensions");
}
void state(auto& io,auto& s){
    io(s.tick,s.generation,s.topology,s.grabbed,s.justGrabbed,s.justReleased,s.grabbedId);
    for(auto body:{&s.hand,&s.prop})
        io(body->position,body->rotation,body->linearVelocity,body->angularVelocity);
    auto& c=s.contacts;
    io(c.sampled,c.valid,c.handTable,c.propTable,c.handProp,c.entered,c.exited,c.cancelled,
       c.status,c.pairCount,c.requiredBytes,c.decodedPairs,c.handTableImpulse,c.handPropImpulse,
       c.handImpulse,c.bodyId);
}
void control(auto& io,auto& c){
    io(c.target,c.grip,c.maxContactPairs,c.generation,c.effectiveTick,c.topology);
}
void rows(auto& io,auto loads,auto drives){
    for(auto& l:loads)io(l.id,l.force,l.torque);
    for(auto& d:drives)io(d.id,d.position,d.rotation,d.linearVelocity,d.angularVelocity,
                          d.frequencyHz,d.dampingRatio,d.maxForce,d.maxTorque);
}
} // namespace

std::vector<std::byte> encodeRecording(const PhysicsConfig& config,std::span<const PhysicsInput> inputs,
                                       std::span<const PhysicsState> states){
    check(!inputs.empty()&&inputs.size()<=maxSteps&&states.size()==inputs.size()+1,
          "Invalid solver recording length");
    Writer out;
    out(magic,version,uint32_t(inputs.size()));
    scene(out,config);
    state(out,states.front());
    for(size_t i=0;i<inputs.size();++i){
        const auto& in=inputs[i];
        control(out,in);
        check(in.loads.size()<=maxRows&&in.drives.size()<=maxRows,"Too many solver control rows");
        out(uint32_t(in.loads.size()),uint32_t(in.drives.size()));
        rows(out,in.loads,in.drives);
        state(out,states[i+1]);
    }
    // Reuse provider admission, including continuity, control and device checks.
    (void)recordedSolver(config,inputs,states);
    const auto sum=assets::digest(out.bytes);
    for(auto b:sum)out.bytes.push_back(std::byte(b));
    return std::move(out.bytes);
}

RecordedScene decodeRecording(std::span<const std::byte> bytes){
    check(bytes.size()>=trailer+12&&bytes.size()<=maxSolverRecordingBytes&&bytes.size()%4==0,
          "Invalid solver recording size");
    Reader in{bytes.first(bytes.size()-trailer)};
    auto sum=assets::digest(in.bytes);
    check(!std::memcmp(sum.data(),bytes.last(trailer).data(),trailer),"Damaged solver recording");
    uint32_t tag,revision,count;
    in(tag,revision,count);
    check(tag==magic&&revision==version,"Unsupported solver recording");
    // Each step has at least 52 control bytes and a 216-byte state.
    check(count&&count<=maxSteps&&count<=in.bytes.size()/268,"Invalid solver recording length");
    PhysicsConfig config;
    config.backend=PhysicsBackend::Cpu;
    scene(in,config);
    std::vector<PhysicsState> states(size_t(count)+1);
    std::vector<PhysicsInput> inputs(count);
    std::vector<std::vector<BodyLoad>> loads(count);
    std::vector<std::vector<BodyDrive>> drives(count);
    state(in,states.front());
    for(size_t i=0;i<count;++i){
        auto& c=inputs[i];
        control(in,c);
        uint32_t n,m;
        in(n,m);
        check(n<=maxRows&&m<=maxRows&&uint64_t(n)*28+uint64_t(m)*72<=in.bytes.size(),
              "Invalid solver recording controls");
        loads[i].resize(n);drives[i].resize(m);
        rows(in,std::span(loads[i]),std::span(drives[i]));
        c.loads=loads[i];c.drives=drives[i];
        state(in,states[i+1]);
    }
    check(in.bytes.empty(),"Trailing solver recording bytes");
    auto provider=recordedSolver(config,inputs,states);
    return {std::move(config),std::move(provider),count};
}
} // namespace studio
