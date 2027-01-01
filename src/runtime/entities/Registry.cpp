#include "Column.hpp"
#include <entt/core/hashed_string.hpp>
#include <cstring>
#include <atomic>
#include <limits>

namespace studio::entities {
namespace {
std::uint64_t freshToken() {
    static std::atomic<std::uint64_t> serial{0};
    auto previous=serial.load(std::memory_order_relaxed);
    do {
        if(previous==std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("No further entity worlds can be allocated");
    } while(!serial.compare_exchange_weak(previous,previous+1,std::memory_order_relaxed));
    return previous+1;
}
}
Registry::Registry():token(freshToken()) {}
Registry::~Registry()=default;

Column& Registry::column(std::string_view name,std::string_view format,uint32_t stride,uint32_t capacity){
    structural();
    if(name.empty()||format.empty()||!stride||!capacity||uint64_t(stride)*capacity>(1ull<<30))
        throw std::invalid_argument("Invalid dynamic component");
    for(auto& column:columns)if(column->label==name){
        if(column->stride_!=stride||column->limit!=capacity||column->format!=format)
            throw std::invalid_argument("Component schema changed inside a world");
        return *column;
    }
    // The EnTT name is internal. Never export it or assume a hash is unique.
    auto id=entt::hashed_string::value(name.data(),name.size());
    while(store.storage(id))++id;
    columns.reserve(columns.size()+1);
    auto result=std::unique_ptr<Column>(new Column(*this,id,name,format,stride,capacity));
    columns.emplace_back(std::move(result));
    return *columns.back();
}

Column::Column(Registry& db,entt::id_type id,std::string_view name,std::string_view type,
               uint32_t bytes,uint32_t capacity)
    :registry(db),index(db.store.storage<Index>(id)),label(name),format(type),
     storage((size_t(bytes)*capacity+15)/16),stride_(bytes),limit(capacity){
    owners.reserve(limit);
    index.reserve(limit);
    // Pre-touch sparse pages for current entities before connecting the
    // removal signal. Later creation of a new entity is a structural change.
    for(auto& [symbol,key]:db.symbols){
        index.emplace(key,Index{});
        index.erase(key);
    }
    db.store.on_destroy<Index>(id).connect<&Column::detached>(*this);
}
void Column::detached(Store&,Registry::Local id){
    auto slot=index.get(id).row;
    if(slot+1!=owners.size()){
        owners[slot]=owners.back();
        std::memcpy(at(slot),at(count()-1),stride_);
        index.get(Registry::Local(owners[slot].key)).row=slot;
    }
    owners.pop_back();
    ++version;
}
uint32_t Column::find(Handle h)const{
    if(!registry.alive(h)||!index.contains(Registry::Local(h.key)))return UINT32_MAX;
    return index.get(Registry::Local(h.key)).row;
}
void Column::put(Handle h,const void* data){
    registry.structural();
    auto id=registry.checked(h);
    if(!data)throw std::invalid_argument("Missing component value");
    uint32_t slot;
    if(index.contains(id))slot=index.get(id).row;
    else{
        slot=count();
        if(slot==limit)throw std::length_error("Full component column");
        index.emplace(id,Index{slot});
        owners.push_back(h);
    }
    std::memmove(at(slot),data,stride_);
    ++version;
}
bool Column::remove(Handle h){
    registry.structural();
    return registry.alive(h)&&index.remove(Registry::Local(h.key));
}


void Registry::revoke() {
    structural();
    for(auto& column:columns){column->index.clear();column->version=0;}
    token=freshToken();
}

Handle Registry::find(std::string_view space,std::string_view label) const {
    checkThread();
    const auto it=symbols.find(Query{space,label});
    return it==symbols.end()?Handle{}:address(it->second);
}

Registry::Query Registry::name(Handle h) const {
    return store.get<Symbol>(checked(h)).position->first;
}

Handle Registry::create(std::string_view space,std::string_view label) {
    structural();
    if(space.empty()||label.empty()||space.contains('\0')||label.contains('\0'))
        throw std::invalid_argument("Invalid entity name");
    auto [it,added]=symbols.try_emplace(Name{space,label});
    if(!added)throw std::invalid_argument("Duplicate entity "+it->first.first+"/"+it->first.second);
    try {
        auto id=store.create();
        try {
            store.emplace<Symbol>(id,it,false);
        } catch(...) {
            retire(id);
            throw;
        }
        it->second=id;
        return address(id);
    } catch(...) {
        symbols.erase(it);
        throw;
    }
}

void Registry::anchor(Handle h) {
    structural();
    store.get<Symbol>(checked(h)).fixed=true;
}

bool Registry::destroy(Handle h) {
    structural();
    if(!alive(h))return false;
    const auto id=Local(h.key);
    const auto symbol=store.get<Symbol>(id);
    if(symbol.fixed)throw std::logic_error("Rebuild the scene to replace a compiled binding");
    retire(id);
    symbols.erase(symbol.position);
    return true;
}

void Registry::retire(Local id) {
    // EnTT skips the tombstone version. Never let an ancient local id become
    // valid again after a full 32-bit version cycle.
    if(entt::to_version(Traits::next(id))==0)revoke();
    store.destroy(id);
}
} // namespace studio::entities
