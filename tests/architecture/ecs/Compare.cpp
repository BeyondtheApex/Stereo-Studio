// One backend per process. Same build, source records, element updates and final checks.
#include <entt/entity/registry.hpp>
#include <flecs.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <Windows.h>
#include <Psapi.h>
#endif

namespace {
using namespace std::literals;
using Clock = std::chrono::steady_clock;
using J = nlohmann::json;
using Index = std::uint32_t;
struct Position { float x, y, z; };
struct Velocity { float x, y, z; };
struct Dirty { Index revision; };
struct Record { Position center; bool dynamic; };

void advance(Position& p, const Velocity& v) {
    p.x += v.x;
    p.y += v.y;
    p.z += v.z;
}
constexpr Velocity motion{.001f, -.004f, -.003f};
constexpr Velocity command{-.03f, .007f, .0005f};

std::int64_t privates() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX data{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&data),sizeof(data)))
        throw std::runtime_error("GetProcessMemoryInfo");
    return static_cast<std::int64_t>(data.PrivateUsage);
#else
    return -1;
#endif
}
template<class Fn> double elapsed(Fn&& fn) {
    auto start = Clock::now();
    fn();
    return std::chrono::duration<double,std::micro>(Clock::now()-start).count();
}

// Fixed lanes as the reference for a compiled update. No dynamic lifetime API.
struct Flat {
    std::vector<Position> positions;
    std::vector<Velocity> velocities;
    std::vector<Index> active;
    std::vector<Dirty> dirty;
    explicit Flat(Index count) : positions(count), dirty(count) {}
    void put(Index i, Record r) {
        positions[i] = r.center;
        if (r.dynamic) {
            active.push_back(i);
            velocities.push_back(motion);
        }
    }
    void run() {
        for (size_t a=0; a<active.size(); ++a) advance(positions[active[a]],velocities[a]);
    }
    Position& at(Index i) { return positions[i]; }
    void set(Index i, Index rev) { dirty[i].revision=rev; }
    Index take(Index i) {
        auto rev=dirty[i].revision;
        dirty[i].revision=0;
        return rev;
    }
    void lifetime() {}
    static constexpr bool recycles=false;
};

enum class Local : std::uint64_t {};
struct EnTT {
    std::vector<Local> keys;
    entt::basic_registry<Local> world;
    explicit EnTT(Index count) : keys(count) {}
    void put(Index i, Record r) {
        auto k=keys[i]=world.create();
        world.emplace<Position>(k,r.center);
        if (r.dynamic) world.emplace<Velocity>(k,motion);
    }
    void run() {
        world.view<Position,const Velocity>().each([](Position& p, const Velocity& v){advance(p,v);});
    }
    Position& at(Index i) {
        if (!world.valid(keys[i])) throw std::runtime_error("invalid EnTT key");
        return world.get<Position>(keys[i]);
    }
    void set(Index i, Index rev) { world.emplace<Dirty>(keys[i],Dirty{rev}); }
    Index take(Index i) {
        auto rev=world.get<Dirty>(keys[i]).revision;
        world.remove<Dirty>(keys[i]);
        return rev;
    }
    void lifetime() {
        auto old=keys[0];
        world.destroy(old);
        keys[0]=world.create();
        if (world.valid(old) || !world.valid(keys[0]) || world.try_get<Position>(keys[0]))
            throw std::runtime_error("stale EnTT key or retained position");
    }
    static constexpr bool recycles=true;
};

struct Flecs {
    flecs::world world;
    std::vector<flecs::entity> keys;
    flecs::query<Position,const Velocity> movers;
    explicit Flecs(Index count)
        : keys(count), movers(world.query_builder<Position,const Velocity>().cached().build()) {}
    void put(Index i, Record r) {
        auto k=keys[i]=world.entity();
        k.set<Position>(r.center);
        if (r.dynamic) k.set<Velocity>(motion);
    }
    void run() {
        movers.each([](Position& p,const Velocity& v){advance(p,v);});
    }
    Position& at(Index i) {
        if (!keys[i].is_alive()) throw std::runtime_error("invalid Flecs key");
        return keys[i].get_mut<Position>();
    }
    void set(Index i, Index rev) { keys[i].set<Dirty>({rev}); }
    Index take(Index i) {
        auto rev=keys[i].get<Dirty>().revision;
        keys[i].remove<Dirty>();
        return rev;
    }
    void lifetime() {
        auto old=keys[0];
        old.destruct();
        keys[0]=world.entity();
        if (old.is_alive() || !keys[0].is_alive() || keys[0].try_get<Position>())
            throw std::runtime_error("stale Flecs key or retained position");
    }
    static constexpr bool recycles=true;
};

template<class T>
J replay(const std::vector<Record>& source, Index ticks) {
    auto count=static_cast<Index>(source.size());
    auto active=std::count_if(source.begin(),source.end(),[](auto r){return r.dynamic;});
    std::vector<Index> edits;
    for(Index i=0;i<count;i+=16) edits.push_back(i);
    // Deterministic varied order without depending on the library's iteration order.
    for(size_t k=1;k<edits.size();++k) std::swap(edits[k],edits[(k*2654435761u)%(k+1)]);
    std::unique_ptr<T> db;
    auto before=privates();
    auto setup=elapsed([&]{
        db=std::make_unique<T>(count);
        for(Index i=0;i<count;++i) db->put(i, source[i]);
    });
    auto resident=privates();
    auto stride=std::clamp(100000u/count,2u,128u);
    for(Index i=0;i<stride;++i) db->run();
    auto run=elapsed([&]{for(Index i=0;i<ticks;++i) db->run();});
    auto write=elapsed([&]{
        for(Index i=0;i<ticks;++i) for (Index j:edits) advance(db->at(j),command);
    });
    std::uint64_t total=0;
    auto mutate=elapsed([&]{
        for(Index i=1;i<=ticks;++i) {
            for (Index j:edits) db->set(j,i);
            for (Index j:edits) total+=db->take(j);
        }
    });
    if (total!=std::uint64_t(ticks)*(ticks+1)/2*edits.size()) throw std::runtime_error("churn checksum");
    db->run(); // updated membership after table transitions
    std::uint64_t hash=14695981039346656037ull;
    for(Index i=0;i<count;++i) {
        const auto& p=db->at(i);
        for(float f:{p.x,p.y,p.z}) hash=(hash^std::bit_cast<Index>(f))*1099511628211ull;
    }
    auto peak=privates();
    if constexpr(T::recycles) for(Index i=0;i<8192;++i) db->lifetime();
    return {{"count",count},{"active",active},{"edits",edits.size()},{"ticks",ticks},{"hash",std::to_string(hash)},
            {"recycleChecked",T::recycles},{"setup_us",setup},{"advance_us",run/ticks},
            {"write_us",write/ticks},{"mutate_us",mutate/ticks},
            {"privateSetup_B",before<0?-1:resident-before},{"privateFinal_B",before<0?-1:peak-before}};
}
Index parse(std::string_view name, Index hi) {
    Index n{};
    auto [p,ec]=std::from_chars(name.data(),name.data()+name.size(),n);
    if(ec!=std::errc{} || p!=name.data()+name.size() || !n || n>hi) throw std::runtime_error("invalid count");
    return n;
}
}

int main(int argc, char** argv) try {
    if(argc!=6) throw std::runtime_error("ecs_compare IR flat|entt|flecs copies scene|dense ticks");
    std::string_view backend=argv[2], density=argv[4];
    if(density!="dense"sv && density!="scene"sv) throw std::runtime_error("unknown density");
    auto copies=parse(argv[3],1024), ticks=parse(argv[5],100000);
    std::vector<Record> source;
    {
        std::ifstream stream(argv[1]);
        auto ir=J::parse(stream);
        const auto& world=ir.at("world").at("instances");
        if(!world.is_array() || world.empty() || world.size()*copies>1000000) throw std::runtime_error("invalid scene count");
        source.reserve(world.size()*copies);
        for(Index i=0;i<copies;++i) for(const auto& o:world) {
            auto p=o.at("center").get<std::array<float,3>>();
            bool dynamic=density=="dense"sv ? source.size()%2==0 : o.value("mass",0.f)>0;
            source.push_back({{p[0],p[1],p[2]},dynamic});
        }
    }
    J result;
    if(backend=="flat"sv) result=replay<Flat>(source,ticks);
    else if(backend=="entt"sv) result=replay<EnTT>(source,ticks);
    else if(backend=="flecs"sv) result=replay<Flecs>(source,ticks);
    else throw std::runtime_error("unknown backend");
    std::cout << result.dump() << '\n';
    return 0;
} catch(const std::exception& ex) {
    std::cerr << ex.what() << '\n';
    return 1;
}
