#pragma once
#include "contracts/generated/RendererIR.hpp"
#include <filesystem>
#include <initializer_list>
#include <map>
#include <span>
#include <string_view>

namespace studio::bridge {
// Unbound shader templates are cold data. Instance-specific resource ranges
// are supplied only after the host knows its mesh, material and view layouts.
class SceneShaders {
public:
    struct Slot {std::string_view name;wire::RenderSlice view;};

    explicit SceneShaders(const std::filesystem::path& folder,std::string_view expectedDigest={});
    const std::filesystem::path& document()const noexcept{return path_;}
    bool hasStream(std::string_view name)const{return streams_.contains(name);}
    size_t size()const noexcept{return entries_.size();}
    void copyTo(const std::filesystem::path& folder)const;
    const wire::RenderShader& shader(std::string_view alias)const;
    wire::RenderStream stream(std::string_view alias,wire::RenderSlice view)const;
    wire::RenderShader bind(std::string_view alias,std::span<const Slot> slots,
                            std::span<const uint32_t> constants={})const;
    wire::RenderShader bind(std::string_view alias,std::initializer_list<Slot> slots,
                            std::span<const uint32_t> constants={})const{
        return bind(alias,std::span<const Slot>(slots.begin(),slots.size()),constants);
    }
private:
    std::filesystem::path path_;
    std::map<std::string,wire::RenderShader,std::less<>> entries_;
    std::map<std::string,wire::RenderStream,std::less<>> streams_;
};
}
