#pragma once
#include "Library.hpp"

namespace studio::render::modules::detail {
struct Package {
    Metadata metadata;
    std::filesystem::path folder;
};
Package read(const std::filesystem::path& root,std::string_view manifest,
             std::uint32_t contract,std::uint32_t configVersion);
std::filesystem::path local(const std::filesystem::path& root,std::string_view name);
std::string fingerprint(std::string_view bytes);
std::vector<size_t> checkImports(std::string_view bytes,const Metadata& meta);
} // namespace studio::render::modules::detail
