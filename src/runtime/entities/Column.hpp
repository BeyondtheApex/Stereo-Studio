#pragma once
#include "Registry.hpp"
#include <cstddef>
#include <span>
#include <vector>

namespace studio::entities {

// A named EnTT storage holds membership and a dense row index. The payload
// stays contiguous even if the underlying EnTT pool spans several pages.
// Registry::destroy removes all attached rows, including dynamic types.
class Column final {
    friend class Registry;
    struct Index { uint32_t row; };
    struct alignas(16) Block { std::byte bytes[16]; };
    using Store=entt::basic_registry<Registry::Local>;
    Registry& registry;
    Store::storage_for_type<Index>& index;
    std::string label,format;
    std::vector<Block> storage;
    std::vector<Handle> owners;
    uint32_t stride_,limit;
    uint64_t version{};
    void detached(Store&,Registry::Local);
    Column(Registry&,entt::id_type,std::string_view,std::string_view,uint32_t,uint32_t);
    std::byte* at(uint32_t row)noexcept{
        return std::as_writable_bytes(std::span(storage)).data()+size_t(row)*stride_;
    }
public:
    Column(const Column&)=delete;
    std::span<const Handle> entities()const noexcept{return owners;}
    const void* data()const noexcept{return storage.data();}
    uint32_t count()const noexcept{return uint32_t(owners.size());}
    uint32_t capacity()const noexcept{return limit;}
    uint64_t revision()const noexcept{return version;}
    uint32_t stride()const noexcept{return stride_;}
    uint32_t find(Handle)const;
    // Structural writes are only allowed at an owner commit point.
    void put(Handle,const void*);
    bool remove(Handle);
};
} // namespace studio::entities
