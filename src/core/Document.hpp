#pragma once
#include "Path.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace studio::core {
// Generated field checks run after JSON decoding. Reject ambiguous keys and
// excessive nesting before any fields can be silently replaced or ignored.
struct DocumentLimits {
    static constexpr size_t levels=32;
    static constexpr auto tooDeep="Program nested too deeply";
    static constexpr auto duplicate="Duplicate program property";
};
class Document {
    using Json=nlohmann::json;
    // Let the library handle JSON syntax, number ranges and UTF-8. Build
    // the DOM once, inserting each decoded key directly into its object.
    // The SAX interface avoids filtering and rebuilding every scalar in a
    // large numeric array just to check depths and property uniqueness.
    template<class Limits> struct Reader {
        Limits rules{};
        std::array<Json*,Limits::levels> containers{};
        std::array<unsigned char,Limits::levels> previousWidth{};
        size_t depth{};
        Json result;
        Json* member{};

        void checkDepth()const{
            if(depth==containers.size())throw std::invalid_argument(Limits::tooDeep);
        }
        template<class T> Json& put(T&& value){
            checkDepth();
            // A container never grows while a descendant is being built.
            // Array reallocation can therefore only affect completed values.
            if(!depth)return result=std::forward<T>(value);
            if(member)return *std::exchange(member,nullptr)=std::forward<T>(value);
            auto& owner=*containers[depth-1];
            auto& hint=previousWidth[depth-1];
            // Repeated short tuples (e.g. vertex and animation records) can
            // avoid growing one element at a time. Reserve only at the first
            // element, never for an empty array or an unbounded JSON count.
            if(hint)owner.get_ref<Json::array_t&>().reserve(std::exchange(hint,0));
            return owner.emplace_back(std::forward<T>(value));
        }
        bool open(Json::value_t kind){
            if constexpr(requires{rules.open(depth,true);})
                rules.open(depth,kind==Json::value_t::object);
            auto& current=put(Json(kind));
            containers[depth++]=&current;
            return true;
        }
        bool start_object(size_t){return open(Json::value_t::object);}
        bool start_array(size_t){return open(Json::value_t::array);}
        bool end_object(){--depth;return true;}
        bool end_array(){
            const size_t count=containers[--depth]->size();
            previousWidth[depth]=count>1&&count<=4?static_cast<unsigned char>(count):0;
            return true;
        }
        bool key(Json::string_t& name){
            checkDepth();
            if constexpr(requires{rules.key(depth,name);})rules.key(depth,name);
            auto [it,ok]=containers[depth-1]->emplace(std::move(name),nullptr);
            if(!ok)throw std::invalid_argument(Limits::duplicate);
            member=&*it;
            return true;
        }
        bool null(){put(nullptr);return true;}
        bool boolean(bool value){put(value);return true;}
        bool number_integer(Json::number_integer_t value){put(value);return true;}
        bool number_unsigned(Json::number_unsigned_t value){put(value);return true;}
        bool number_float(Json::number_float_t value,const Json::string_t&){put(value);return true;}
        bool string(Json::string_t& value){put(std::move(value));return true;}
        bool binary(Json::binary_t& value){put(std::move(value));return true;}
        template<class Error> bool parse_error(size_t,const std::string&,const Error& error){throw error;}
    };
    std::filesystem::path file;
    size_t bytes{};
    Json value;
    std::string original;
    Document(const std::filesystem::path& path,std::string text,bool watch):
        file(path),bytes(text.size()),value(parse(text)){
        if(watch)original=std::move(text);
    }
public:
    static constexpr size_t limit=128u*1024*1024;
    // Input can be a UTF-8 view or owned asset bytes. Optional envelope
    // rules run before opening containers or admitting a new property.
    template<class Limits=DocumentLimits>
    static Json parse(std::string_view text){
        // The JSON library also treats a zero byte as end of input, even
        // when more bytes follow. Reject a valid prefix with a hidden tail.
        if(text.find('\0')!=text.npos)throw std::invalid_argument("Unexpected zero byte in JSON");
        Reader<Limits> reader;
        if(!Json::sax_parse(text,&reader))throw std::invalid_argument("Invalid program");
        return std::move(reader.result);
    }
    template<class Limits=DocumentLimits>
    static Json parse(std::span<const std::uint8_t> bytes){
        const auto* data=bytes.empty()?"":reinterpret_cast<const char*>(bytes.data());
        return parse<Limits>(std::string_view(data,bytes.size()));
    }
    template<class Wire,class Limits=DocumentLimits,class Input>
    static Wire decode(const Input& text){
        return parse<Limits>(text).template get<Wire>();
    }
    static std::string readSource(const std::filesystem::path& path,size_t maxBytes=limit){
        if(!std::filesystem::is_regular_file(path))throw std::invalid_argument("Program missing: "+pathText(path));
        std::ifstream input(path,std::ios::binary|std::ios::ate);
        const auto length=std::streamoff(input.tellg());
        if(length<=0||uint64_t(length)>maxBytes)
            throw std::invalid_argument("Invalid document length "+std::to_string(length)+
                " (limit "+std::to_string(maxBytes)+"): "+pathText(path));
        std::string source(size_t(length),'\0');
        if(!input.seekg(0).read(source.data(),length)||input.peek()!=std::char_traits<char>::eof()||input.bad())
            throw std::invalid_argument("Program changed while reading: "+pathText(path));
        return source;
    }
    template<class OnRead>
    static Document read(const std::filesystem::path& path,size_t maxBytes,bool watch,OnRead&& afterRead){
        auto source=readSource(path,maxBytes);
        afterRead(source.size());
        return Document(path,std::move(source),watch);
    }
    static Document read(const std::filesystem::path& path,size_t maxBytes=limit,bool watch=false){
        return read(path,maxBytes,watch,[](size_t){});
    }
    // A watched source must identify the bytes actually parsed. Reopening
    // the path could pair the admitted tree with a newer, invalid file.
    std::string_view originalBytes()const noexcept{return original;}
    const std::filesystem::path& path()const{return file;}
    size_t size()const{return bytes;}
    const Json& root()const{return value;}
    Json take()&&{return std::move(value);}
};
} // namespace studio::core
