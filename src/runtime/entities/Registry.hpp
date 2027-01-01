#pragma once
#include "Handle.hpp"
#include <entt/entity/registry.hpp>
#include <entt/resource/resource.hpp>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace studio::entities {

class Column;

// Host-side component API. Native systems compiled with the engine can use
// typed views. Plugins and channels exchange Handle values, never EnTT types.
class Registry final {
    enum class Local:std::uint64_t {};
    using Traits=entt::entt_traits<Local>;
    static_assert(Traits::entity_mask==0xffffffffull && Traits::version_mask==0xffffffffull);

    static_assert(Traits::to_version(Traits::next(Traits::construct(7u,0xfffffffeu)))==0);

    using Name=std::pair<std::string,std::string>;
    using Query=std::pair<std::string_view,std::string_view>;
    struct Less {
        using is_transparent=void;
        bool operator()(const Query& a,const Query& b) const noexcept {return a<b;}
    };
    using Names=std::map<Name,Local,Less>;
    struct Symbol {
        Names::iterator position;
        bool fixed{};
    };
    template<class T> struct Resource { entt::resource<const T> value; };
    Names symbols;
    friend class Column;
    std::vector<std::unique_ptr<Column>> columns;
    entt::basic_registry<Local> store;
    std::thread::id owner=std::this_thread::get_id();
    std::uint64_t token;
    bool visiting{};

    Handle address(Local id) const noexcept {return {token,entt::to_integral(id)};}
    Local checked(Handle h) const {
        if(!alive(h))throw std::invalid_argument("Foreign or stale entity");
        return Local(h.key);
    }
    void checkThread() const {
        if(owner!=std::this_thread::get_id())throw std::logic_error("Registry access from a foreign thread");
    }
    void structural() const {
        checkThread();
        if(visiting)throw std::logic_error("Structural change during entity iteration");
    }
    friend class Scene;
    void handover(std::thread::id to) {
        structural();
        if(to==std::thread::id{})throw std::invalid_argument("Missing registry owner");
        owner=to;
    }
    void retire(Local);
    void anchor(Handle); // compiled bindings are replaced as a unit
public:
    Registry();
    ~Registry();
    Column& column(std::string_view name,std::string_view format,uint32_t stride,uint32_t capacity);
    Registry(const Registry&)=delete;
    Registry& operator=(const Registry&)=delete;

    // The world token is fresh on load, reset, and local version overflow.
    std::uint64_t world() const {checkThread();return token;}
    void revoke();
    std::size_t size() const {checkThread();return symbols.size();}
    bool alive(Handle h) const {checkThread();return h.world==token&&store.valid(Local(h.key));}
    Handle create(std::string_view space,std::string_view name);
    Handle find(std::string_view space,std::string_view name) const;
    bool destroy(Handle h);
    Query name(Handle h) const; // views valid until the entity is destroyed

    // Component pointers are borrowed until the next structural operation.
    template<class T> bool has(Handle h) const {
        return alive(h)&&store.all_of<T>(Local(h.key));
    }
    template<class T,class... A> decltype(auto) emplace(Handle h,A&&... args) {
        structural();
        auto id=checked(h);
        if(store.all_of<T>(id))throw std::invalid_argument("Duplicate component");
        return store.emplace<T>(id,std::forward<A>(args)...);
    }
    template<class T> T* get(Handle h) {
        return alive(h)?store.try_get<T>(Local(h.key)):nullptr;
    }
    template<class T> const T* get(Handle h) const {
        return alive(h)?store.try_get<T>(Local(h.key)):nullptr;
    }
    template<class T> bool remove(Handle h) {
        structural();
        return alive(h)&&store.remove<T>(Local(h.key))!=0;
    }
    template<class... T,class Fn> void each(Fn&& fn) {
        structural();
        struct Visit {
            bool& active;
            explicit Visit(bool& flag):active(flag){active=true;}
            ~Visit(){active=false;}
        } guard(visiting);
        auto v=store.view<T...>();
        v.each([&](Local id,auto&... values){std::invoke(fn,address(id),values...);});
    }

    // Shared immutable assets survive unbinding when an older snapshot still
    // holds a lease. Resource type and lifetime are independent of draw slots.
    template<class T> void attach(Handle h,std::shared_ptr<const T> asset) {
        if(!asset)throw std::invalid_argument("Missing resource");
        emplace<Resource<T>>(h,entt::resource<const T>{std::move(asset)});
    }
    template<class T> std::shared_ptr<const T> retain(Handle h) const {
        auto* lease=get<Resource<T>>(h);
        return lease?lease->value.handle():nullptr;
    }
};
} // namespace studio::entities
