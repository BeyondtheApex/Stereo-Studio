#pragma once
#include "runtime/Launch.hpp"
#include <algorithm>
#include <cmath>
#include <functional>
#include <set>
#include <span>
#include <string>
#include <string_view>

namespace studio::host {
// Programs expose names. The launch receipt owns the clock definitions. Bind
// only after the command line has resolved the actual presentation count.
inline void checkLaunchEvents(const Options& o,std::span<const std::string> expected,std::string_view domain){
    if(!o.eventSources){
        if(!expected.empty())ensure(false,"Unbound "+std::string(domain)+" events require an event source");
        return;
    }
    ensure(!expected.empty(),"Pipeline events require a named output in this program");
    std::set<std::string_view> seen;
    for(const auto& source:o.eventSources->sources){
        ensure(std::ranges::find(expected,source.name)!=expected.end()&&seen.insert(source.name).second,
               "Unknown or duplicate "+std::string(domain)+" event "+source.name);
        ensure(source.frames.has_value()!=source.frequencyHz.has_value(),
               "Expected a single source for "+source.name);
        if(const auto& frames=source.frames){
            ensure(!frames->empty(),"Empty launch event schedule for "+source.name);
            ensure(std::ranges::adjacent_find(*frames,std::greater_equal<>{})==frames->end(),
                   "Unordered launch event frames for "+source.name);
            ensure(!o.frames||frames->back()<o.frames,"Launch event outside requested duration "+source.name);
        }else ensure(std::isfinite(*source.frequencyHz)&&*source.frequencyHz>0&&std::isfinite(1. / *source.frequencyHz),
                     "Invalid launch event rate for "+source.name);
    }
    ensure(seen.size()==expected.size(),"Missing "+std::string(domain)+" event source");
}
} // namespace studio::host
