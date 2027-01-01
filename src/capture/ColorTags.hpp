#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <ostream>
#include <string_view>

namespace studio::photo {

// PNG 3, table 17. All image writers receive sRGB-encoded display values.
// Alpha stays linear. Relative colorimetric intent matches existing previews.
inline constexpr auto srgbChunks=[]() consteval {
    std::array<std::uint8_t,13+16+44> data{};
    std::size_t pos=0;
    auto word=[&](std::uint32_t n) {
        for(int shift=24;shift>=0;shift-=8)data[pos++]=std::uint8_t(n>>shift);
    };
    auto chunk=[&](std::string_view name,auto values) {
        const auto size=std::uint32_t(values.size()*sizeof(values.front()));
        word(size);
        auto start=pos;
        for(auto c:name)data[pos++]=std::uint8_t(c);
        for(auto v:values) {
            if constexpr(sizeof(v)==1)data[pos++]=std::uint8_t(v);
            else word(v);
        }
        std::uint32_t crc=0xffffffffu;
        for(auto i=start;i<pos;++i) {
            crc^=data[i];
            for(int bit=0;bit<8;bit++)crc=(crc>>1)^((crc&1u)?0xedb88320u:0u);
        }
        word(~crc);
    };
    chunk("sRGB",std::array<std::uint8_t,1>{1});
    chunk("gAMA",std::array<std::uint32_t,1>{45455});
    chunk("cHRM",std::array<std::uint32_t,8>{31270,32900,64000,33000,30000,60000,15000,6000});
    return data;
}();

// stb and fpng emit a PNG signature followed by the mandatory 13-byte IHDR.
// Splice once after the complete IHDR without reallocating or shifting IDAT.
struct TaggedPng {
    std::ostream& stream;
    std::size_t prefix=8+12+13;
    void write(const void* data,std::size_t count) {
        auto* p=static_cast<const char*>(data);
        if(prefix) {
            auto n=std::min(count,prefix);
            stream.write(p,std::streamsize(n));
            prefix-=n;p+=n;count-=n;
            if(!prefix)stream.write(reinterpret_cast<const char*>(srgbChunks.data()),srgbChunks.size());
        }
        if(count)stream.write(p,std::streamsize(count));
    }
};

} // namespace studio::photo
