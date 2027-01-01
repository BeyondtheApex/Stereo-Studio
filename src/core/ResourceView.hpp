#pragma once
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <type_traits>

namespace studio::resources {

// Identity is scoped to a registered producer. The content sequence is
// independent of frame indices, interpolation phase and GPU semaphore values.
struct Version {
    uint64_t world{},generation{},sequence{};
    // Zero for raw state. Two transforms of the same input may produce
    // different bytes, even for the same logical display and time.
    uint64_t revision{};
    constexpr explicit operator bool()const noexcept{return world&&generation&&sequence;}
    constexpr bool operator==(const Version&)const noexcept=default;
};

struct TickSample {
    Version version;
    uint64_t tick{};
    constexpr bool operator==(const TickSample&)const noexcept=default;
};

// Selection for ordered, completed raw publications. Revisions (e.g. two
// transforms of one sample) are separate graph outputs. A busy reader can
// keep its own lease only after checking the producer and time horizon.
enum class Selection { Fresh,Unchanged,Busy,Future,OldEpoch };
struct Series {
    uint64_t world{},generation{};
    constexpr explicit Series(Version origin)noexcept:world(origin.world),generation(origin.generation){}
    constexpr bool owns(Version v)const noexcept{
        return v&&!v.revision&&v.world==world&&v.generation==generation;
    }
    constexpr bool usable(TickSample held,uint64_t through)const noexcept{
        return held==TickSample{}||(owns(held.version)&&held.tick<=through);
    }
    constexpr Selection select(TickSample held,TickSample next,uint64_t through)const noexcept{
        if(!usable(held,through)||!owns(next.version))return Selection::OldEpoch;
        if(held.version){
            if(held==next)return Selection::Unchanged;
            if(next.tick<=held.tick||next.version.sequence<=held.version.sequence)return Selection::OldEpoch;
        }
        return next.tick>through?Selection::Future:Selection::Fresh;
    }
};

// Logical records inside a whole descriptor. Do not align a matrix or
// particle slice up to the device's minStorageBufferOffsetAlignment.
struct Rows {
    uint32_t firstByte{},strideBytes{},count{};
    constexpr uint64_t bytes()const noexcept{return uint64_t(strideBytes)*count;}
    constexpr bool fits(uint64_t capacity)const noexcept{
        return strideBytes && firstByte<=capacity && bytes()<=capacity-firstByte;
    }
    constexpr bool operator==(const Rows&)const noexcept=default;
};

template<class T> struct Segment {
    uint32_t first{};
    std::span<const T> rows;
};

// Borrowed only for a synchronous host task. The producer owns the segment
// array and the source records until it returns. A queued handoff must pin
// that owner separately. Never retain source pointers in a GPU frame slot.
// Destination is a disjoint mapped range owned by the current consumer.
template<class T> struct HostView {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T)<=UINT32_MAX);
    Version version;
    uint32_t count{};
    std::span<const Segment<T>> segments;

    constexpr Rows layout()const noexcept{return {0,uint32_t(sizeof(T)),count};}
    void write(std::span<std::byte> destination,Version expected)const{
        if(!version || version!=expected)throw std::invalid_argument("Stale host publication");
        if(!layout().fits(destination.size_bytes()))throw std::out_of_range("Upload range too small");
        // Validate the complete destination before writing a single byte.
        uint32_t end=0;
        for(auto& part:segments){
            if(part.first!=end || part.rows.size()>count-end)
                throw std::invalid_argument("Discontinuous host segments");
            end+=uint32_t(part.rows.size());
        }
        if(end!=count)throw std::invalid_argument("Incomplete host publication");
        for(auto& part:segments)if(!part.rows.empty()){
            std::memcpy(destination.data()+sizeof(T)*part.first,part.rows.data(),part.rows.size_bytes());
        }
    }
};
} // namespace studio::resources
