#pragma once
#include "contracts/generated/ClockValues.hpp"
#include "control/Protocol.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace studio::startup {
inline double number(const contract::LaunchField& field,const std::string& word){
    const auto invalid=[&](){throw std::invalid_argument("Invalid argument "+std::string(field.flag));};
    double value{};
    size_t end{};
    try{value=std::stod(word,&end);}
    catch(const std::invalid_argument&){invalid();}
    catch(const std::out_of_range&){invalid();}
    if(end!=word.size()||!std::isfinite(value)||value<field.low||value>field.high)invalid();
    if(field.kind==contract::LaunchKind::Count&&std::floor(value)!=value)
        throw std::invalid_argument("Expected an integer "+std::string(field.flag));
    if(!field.choices.empty()&&field.choices.find("|"+std::to_string(uint32_t(value))+"|")==field.choices.npos)
        invalid();
    return value;
}
inline std::pair<uint32_t,uint32_t> extent(const std::string& word){
    std::istringstream in(word);
    int w=0,h=0;char sep{};
    in>>w>>sep>>h;
    using namespace contract::launchDefault;
    if(!in||!in.eof()||(sep!='x'&&sep!='X')||w<widthLow||w>widthHigh||h<heightLow||h>heightHigh)
        throw std::invalid_argument("Invalid dimensions");
    return {uint32_t(w),uint32_t(h)};
}
// A receipt may retain an overridden value. Check it before selection so
// even a hidden invalid field cannot enter a reusable launch description.
inline void checkValue(const contract::LaunchField& field,const std::string& word){
    switch(field.kind){
    case contract::LaunchKind::Number:
    case contract::LaunchKind::Count:number(field,word);break;
    case contract::LaunchKind::Extent:extent(word);break;
    case contract::LaunchKind::Text:{
        // Host receipts contain valid UTF-8. Schema text limits count Unicode
        // scalar values, not code units or bytes.
        const auto length=std::ranges::count_if(word,[](unsigned char c){return (c&0xc0)!=0x80;});
        if(field.key==contract::LaunchKey::InputIpc&&!control::validChannel(word))
            throw std::invalid_argument("Invalid --ipc channel");
        if(length<field.low||(field.high>0&&length>field.high))
            throw std::invalid_argument("Invalid argument "+std::string(field.flag));
        if(!field.choices.empty()&&(word.find('|')!=word.npos||
           field.choices.find("|"+word+"|")==field.choices.npos))
            throw std::invalid_argument("Unrecognized value for "+std::string(field.flag));
        break;
    }
    case contract::LaunchKind::Switch:throw std::invalid_argument("Unexpected value after "+std::string(field.flag));
    }
}
} // namespace studio::startup
