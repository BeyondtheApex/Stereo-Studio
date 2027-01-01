#pragma once
// Typed construction for generated transport records. Used only at admission.
// nlohmann::json owns parsing. Never expose its storage in a live world.
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <initializer_list>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>
#include <variant>

namespace studio::wire::detail {
using Json=nlohmann::json;
// Only the exception path materializes text. Successful array decoding does
// not allocate path segments, format indices, or keep a stack of cursors.
inline std::string segment(std::string_view name) {
    constexpr std::string_view letters="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_";
    if(!name.empty()&&letters.contains(name.front())&&
       name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789")==name.npos)
        return std::string(name);
    // Untrusted keys may contain control bytes, dots or brackets.
    constexpr size_t limit=128;
    const auto json=Json(std::string(name.substr(0,limit)));
    return "["+json.dump(-1,' ',true,Json::error_handler_t::replace)+(name.size()>limit?"...]":"]");
}
inline std::string segment(size_t i) {return "["+std::to_string(i)+"]";}
class DecodeError final:public std::invalid_argument {
public:
    DecodeError(const std::string& why,const std::string& where)
        :std::invalid_argument(why+" at "+where),reason(why),path(where){}
    const std::string reason,path;
};
// Keep a reference while visiting a range. A failing element reports its
// current index without installing a separate recovery block per scalar.
template<class Key,class F> void decodeAt(const Key& key,F&& f) {
    try { f(); }
    catch(const DecodeError& e) {
        throw DecodeError(e.reason,segment(key)+(e.path.starts_with('[')?"":".")+e.path);
    }
    catch(const std::invalid_argument& e) {throw DecodeError(e.what(),segment(key));}
}
[[noreturn]] inline void invalidField(std::string_view name) {
    throw DecodeError("Invalid value: "+std::string(name),segment(name));
}
struct Range {
    double low=-std::numeric_limits<double>::max();
    double high=std::numeric_limits<double>::max();
    void check(double n,std::string_view field) const {
        if(!std::isfinite(n)||n<low||n>high)
            throw std::invalid_argument("Out of range: "+std::string(field));
    }
};
// A valid decimal endpoint can round just outside its interval when stored
// as a float. Export the original endpoint if and only if that rounding is
// reversible. Invalid in-memory values must never be clamped into the range.
inline double encodeNumbers(float value,Range interval) {
    if(!std::isfinite(value))throw std::invalid_argument("Non-finite transport number");
    const double wide=value;
    if(wide<interval.low&&value==static_cast<float>(interval.low))return interval.low;
    if(wide>interval.high&&value==static_cast<float>(interval.high))return interval.high;
    return wide;
}
template<class C> Json encodeNumbers(const C& values,Range interval) {
    Json out=Json::array();
    out.get_ref<Json::array_t&>().reserve(values.size());
    for(const auto& value:values)out.push_back(encodeNumbers(value,interval));
    return out;
}
[[noreturn]] inline void invalid(std::string_view field) {
    throw std::invalid_argument("Invalid value: "+std::string(field));
}
inline void checkText(const std::string& s,Range length,std::string_view field) {
    // nlohmann validates UTF-8 during parsing. JSON Schema counts code points.
    size_t chars=0;
    for(unsigned char c:s)chars+=(c&0xc0)!=0x80;
    length.check(double(chars),field);
}
template<class T> void load(const Json& value,T& out,std::string_view name,Range range={},Range={}) {
    if constexpr(std::is_same_v<T,bool>) {
        if(!value.is_boolean())invalid(name);
    } else if constexpr(std::is_arithmetic_v<T>) {
        if(!value.is_number())invalid(name);
        const double n=value.get<double>();
        range.check(n,name);
        if constexpr(std::is_integral_v<T>)if(std::trunc(n)!=n)invalid(name);
        if(n<double(std::numeric_limits<T>::lowest())||n>double(std::numeric_limits<T>::max()))invalid(name);
        // Avoid decoding a floating token twice. Preserve direct integer
        // conversions, including 64-bit sources with more than 53 bits.
        if constexpr(std::is_floating_point_v<T>){
            if(value.is_number_float()){out=static_cast<T>(n);return;}
        }
    } else if constexpr(std::is_same_v<T,std::string>) {
        if(!value.is_string())invalid(name);
        checkText(value.get_ref<const std::string&>(),range,name);
    }
    value.get_to(out);
}
template<class T>
void load(const Json& value,std::map<std::string,T>& out,
                 std::string_view name,Range count,Range text,Range keys) {
    if(!value.is_object())invalid(name);
    count.check(double(value.size()),name);
    for(auto it=value.begin();it!=value.end();++it)decodeAt(it.key(),[&]{
        checkText(it.key(),keys,name);
        load(it.value(),out.try_emplace(it.key()).first->second,name,text);
    });
}
inline void load(const Json& value,std::variant<std::string,std::uint32_t>& out,
                 std::string_view name,Range text,Range index) {
    if(value.is_string())load(value,out.emplace<0>(),name,text);
    else load(value,out.emplace<1>(),name,index);
}
template<class T,size_t N>
void load(const Json& value,std::array<T,N>& out,std::string_view name,Range range={},Range elements={}) {
    const auto* rows=value.get_ptr<const Json::array_t*>();
    if(!rows||rows->size()!=N)invalid(name);
    range.check(double(N),name);
    size_t i=0;
    decodeAt(i,[&]{for(;i<N;++i)load((*rows)[i],out[i],name,elements);});
}
template<class T,class... Extra>
void load(const Json& value,std::vector<T>& out,std::string_view name,Range range={},Range elements={},Extra... extra) {
    const auto* rows=value.get_ptr<const Json::array_t*>();
    if(!rows)invalid(name);
    range.check(double(rows->size()),name);
    out.reserve(rows->size());
    size_t index=out.size();
    decodeAt(index,[&]{
        for(const auto& item:*rows){
            load(item,out.emplace_back(),name,elements,extra...);
            ++index;
        }
    });
}
class Record final {
public:
    Record(const Json& obj,std::string_view model):object(obj.get_ptr<const Json::object_t*>()),type(model) {
        if(!object)invalid(model);
    }
    // Record fields whose C++ type depends on the JSON value (a tagged
    // choice is a separate record and follows the ordinary field path).
    template<class F>
    void choice(const char* key,bool required,F&& readValue) {
        const auto it=object->find(std::string_view(key));
        if(it==object->end()) {
            if(required)throw DecodeError(std::string(type)+" missing "+key,segment(key));
            return;
        }
        ++read;
        decodeAt(key,[&]{readValue(it->second);});
    }
    template<class T,class... Extra>
    void field(const char* key,T& destination,bool required,Range range={},Range elements={},Extra... extra) {
        choice(key,required,[&](const Json& value){
            if constexpr(requires { destination.has_value(); destination.emplace(); }) {
                load(value,destination.emplace(),key,range,elements,extra...);
            } else load(value,destination,key,range,elements,extra...);
        });
    }
    bool complete()const {return object->size()==read;}
    [[noreturn]] void unknown(std::initializer_list<std::string_view> known)const {
        for(const auto& [key,value]:*object) {
            if(std::ranges::find(known,key)==known.end())
                throw DecodeError("Unknown field in "+std::string(type),segment(key));
        }
        throw std::logic_error("Decoder field list disagrees with "+std::string(type));
    }
private:
    const Json::object_t* object;
    std::string_view type;
    size_t read{};
};
}
