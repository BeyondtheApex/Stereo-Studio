#include "core/Document.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <vector>

using studio::core::Document;
using Json=nlohmann::json;
namespace {
void check(bool result,const char* failure){
    if(!result)throw std::runtime_error(failure);
}

void rejected(const std::string& input,std::string_view reason={}){
    try{static_cast<void>(Document::parse(input));}
    catch(const std::exception& e){
        check(std::string_view(e.what()).contains(reason),"Unexpected diagnostic");
        return;
    }
    throw std::runtime_error("Ambiguous or malformed input accepted");
}

void accepted(const std::string& input){
    const auto expected=Json::parse(input);
    const auto actual=Document::parse(input);
    check(actual==expected&&actual.dump()==expected.dump(),"Document decoding changed");
}

void contracts(){
    struct Envelope : studio::core::DocumentLimits {
        void key(size_t depth,std::string_view name)const{
            if(depth!=1||name!="ok")throw std::invalid_argument("Unexpected envelope key");
        }
    };
    const std::vector<std::uint8_t> bytes{'{','"','o','k','"',':','4','}'};
    check(Document::parse<Envelope>(bytes).at("ok")==4,"Byte input lost");
    check(Document::decode<unsigned>("53")==53,"Scalar document lost");
    bool rejectedKey=false;
    try{static_cast<void>(Document::parse<Envelope>(R"({"o\u006b":{"ok":4}})"));}
    catch(const std::invalid_argument& e){rejectedKey=std::string_view(e.what())=="Unexpected envelope key";}
    check(rejectedKey,"Envelope key policy ignored");
    rejected(std::string("{}\0{}",5),"zero byte");
    const auto nested=[](size_t count,std::string body){
        return std::string(count,'[')+body+std::string(count,']');
    };
    accepted(nested(31,"1"));
    accepted(nested(32,""));
    accepted(nested(31,"{}"));
    accepted(R"([[1,2,3,4],[],[true,null],{},["t",2,3],[0],[],[[0,1,2],[0,1]],[-1,0,1,2,3]])");
    accepted(R"({"a":[1,2,3,4],"b":{"c":[0,1,2,3]},"d":["x",["y"],{}],"e":[0]})");
    rejected(nested(32,"1"),"nested too deeply");
    rejected(nested(32,"{}"),"nested too deeply");
    rejected(nested(31,R"({"a":1})"),"nested too deeply");
    accepted(R"({"":{"a":[null,true,false,{}]},"x":{"a":["abc","\u00e9","\ud83d\ude80"]}})");
    accepted(R"([{"b":3},{"b":4},[{"b":[]},true],null,5])");
    accepted(R"([-9223372036854775808,18446744073709551615,0,-0.0,1.25e40])");
    accepted("\xef\xbb\xbf{\"a\":true}");
    for(auto text:{"null","false","0","-1","1e-4",R"("abc")"})accepted(text);
    for(auto text:{R"({"a":1,"a":2})",R"({"outer":{"a":[],"\u0061":null}})",
                   R"([{"":true,"":{}}])",R"({"a\u0000b":null,"a\u0000b":[]})",
                   R"({"a":{"b":1},"a":{"c":1}})"})rejected(text,"Duplicate program property");
    for(auto text:{"","[","]","{} {}","true,","[0,]","1e10000",R"("\udcff")","\"\xc0\x80\""})rejected(text);
}

// The paired builds use the same driver, workload and timing boundaries.
// Keep reference parsing, equality and formatting outside the samples.
void measure(const std::filesystem::path& file,int count){
    using Clock=std::chrono::steady_clock;
    auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
    const auto source=Document::readSource(file);
    const auto expected=Json::parse(source);
    check(Document::read(file,source.size()).root()==expected,"Document mismatch");
    try{
        static_cast<void>(Document::read(file,source.size()-1));
        throw std::runtime_error("Oversized program accepted");
    }catch(const std::invalid_argument&){}
    Json samples=Json::array();
    for(int i=0;i<count;++i){
        const auto begin=Clock::now();
        const auto bytes=Document::readSource(file);
        const auto fetched=Clock::now();
        auto value=Document::parse(bytes);
        const auto parsed=Clock::now();
        check(source==bytes&&value==expected,"Input changed during sampling");
        const auto disposing=Clock::now();
        value=nullptr;
        samples.push_back({{"read_ms",ms(begin,fetched)},{"parse_ms",ms(fetched,parsed)},
                           {"dispose_ms",ms(disposing,Clock::now())}});
    }
    std::cout<<Json{{"bytes",source.size()},{"iterations",count},{"samples",samples},
                   {"read_includes_parse",false}}.dump()<<"\n";
}
}
int main(int argc,char** argv){
    try{
        contracts();
        if(argc==1)return 0;
        check(argc==3,"Expected document path and iteration count");
        auto count=std::stoi(argv[2]);
        check(count>=1&&count<=10000,"Unexpected iteration count");
        measure(studio::utf8Path(argv[1]),count);
        return 0;
    }catch(const std::exception& e){
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}
