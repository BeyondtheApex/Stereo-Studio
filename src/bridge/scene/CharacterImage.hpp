#pragma once
#include "core/Check.hpp"
#include "character/Character.hpp"
#include <climits>
#include <memory>
#include <stb_image.h>

namespace studio::bridge {
// Admission is per encoded source, regardless of how many material slots or
// texture interpretations refer to it. Decode only the selected cold pages.
struct CharacterImage {
    int w{},h{};
    std::unique_ptr<unsigned char,decltype(&stbi_image_free)> pixels{nullptr,&stbi_image_free};

    size_t bytes()const noexcept{return size_t(w)*h*4;}
    void admit(const CharacterTexture& texture,size_t& total){
        if(w)return;
        const auto& data=texture.bytes;
        int width{},height{};
        ensure(data.size()<INT_MAX&&stbi_info_from_memory(data.data(),int(data.size()),&width,&height,nullptr)!=0&&
               width>0&&height>0&&width<=8192&&height<=8192,"Unreadable or oversized asset texture");
        const size_t size=size_t(width)*height*4;
        ensure(total<=512ull*1024*1024-size,"Decoded textures exceed staging budget");
        w=width;h=height;
        total+=size;
    }
    void decode(const CharacterTexture& texture){
        const auto& data=texture.bytes;
        ensure(w&&h&&data.size()<INT_MAX,"Texture not admitted");
        int width{},height{};
        pixels.reset(stbi_load_from_memory(data.data(),int(data.size()),&width,&height,nullptr,4));
        ensure(pixels&&width==w&&height==h,"Texture decode failed");
    }
};
} // namespace studio::bridge
