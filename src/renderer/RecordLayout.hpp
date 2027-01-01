#pragma once
#include <spirv_reflect.h>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace studio::render {
// Record data passed between shader stages. Read from the actual module even
// when no source manifest or Slang reflection JSON is present at runtime.
struct RecordLayout {
    using Words=std::span<const uint32_t>;
    using Types=std::unordered_map<uint32_t,Words>;
    struct Layout {std::string signature;uint32_t bytes{};};
    const std::string& entry;
    Types types;
    std::unordered_map<uint32_t,uint32_t> constants;
    explicit RecordLayout(const std::string& label):entry(label){}
    void require(bool ok,const char* message)const{
        if(!ok)throw std::invalid_argument(entry+" "+message);
    }
    uint32_t fixed(uint32_t id)const{
        require(constants.contains(id),"expected a literal index or count");
        return constants.at(id);
    }
    void append(Layout& layout,uint32_t id,unsigned depth=0)const{
        require(depth<=16&&types.contains(id)&&layout.signature.size()<2048,"unsupported shader record");
        const auto type=types.at(id);
        require(layout.bytes<=UINT32_MAX-16,"record size overflow");
        switch(SpvOp(type[0]&0xffff)){
        case SpvOpTypeStruct:
            layout.signature+='{';
            for(auto member:type.subspan(2))append(layout,member,depth+1);
            layout.signature+='}';break;
        case SpvOpTypeArray:{
            require(type.size()==4,"invalid record array");
            const auto n=fixed(type[3]);
            require(n&&n<=65536,"invalid record array size");
            layout.signature+='['+std::to_string(n)+']';
            const auto before=layout.bytes;
            append(layout,type[2],depth+1);
            const uint64_t bytes=before+uint64_t(n)*(layout.bytes-before);
            require(bytes<=UINT32_MAX,"record array overflow");
            layout.bytes=uint32_t(bytes);break;
        }
        case SpvOpTypeVector:
            require(type.size()==4&&type[3]>=2&&type[3]<=4,"invalid record vector");
            layout.signature+=char('0'+type[3]);
            append(layout,type[2],depth+1);
            layout.bytes+=4*(type[3]-1);break;
        case SpvOpTypeFloat:
            require(type.size()==3&&type[2]==32,"expected float32 record data");
            layout.signature+='f';layout.bytes+=4;break;
        case SpvOpTypeInt:
            require(type.size()==4&&type[2]==32,"expected 32-bit record data");
            layout.signature+=type[3]?'i':'u';layout.bytes+=4;break;
        default:require(false,"unsupported record data type");
        }
    }
    uint32_t value(Words op)const{
        require(op.size()>=4&&types.contains(op[1]),"invalid shader variable");
        auto pointer=types.at(op[1]);
        require(pointer.size()==4&&SpvOp(pointer[0]&0xffff)==SpvOpTypePointer&&pointer[2]==op[3],
                "invalid shader pointer");
        return pointer[3];
    }
    Layout layout(uint32_t id)const{
        Layout result;
        append(result,id);
        require(result.bytes!=0,"empty shader record");
        return result;
    }
    template<class F> void inspect(Words words,F&& visitor){
        require(words.size()>=5,"invalid SPIR-V");
        for(words=words.subspan(5);!words.empty();){
            const auto length=words.front()>>16;
            require(length&&length<=words.size(),"truncated SPIR-V");
            auto op=words.first(length);
            auto code=SpvOp(op[0]&0xffff);
            switch(code){
            case SpvOpTypeStruct:case SpvOpTypeVector:case SpvOpTypePointer:
            case SpvOpTypeInt:case SpvOpTypeFloat:case SpvOpTypeArray:
                require(length>=2,"invalid shader type");
                types.emplace(op[1],op);break;
            case SpvOpConstant:
                if(length==4)constants.emplace(op[2],op[3]);
                break;
            default:visitor(code,op);
            }
            words=words.subspan(length);
        }
    }
};
}
