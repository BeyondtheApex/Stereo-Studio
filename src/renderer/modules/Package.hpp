#pragma once
#include "Library.hpp"

namespace studio::render::modules::detail {
struct Package {
    std::filesystem::path folder;
    PackageInfo info;
    std::map<std::string,PassInfo,std::less<>> passes;
    Metadata select(std::string_view name,std::uint32_t contract,std::uint32_t configVersion)const;
};
Package read(const std::filesystem::path& root,std::string_view manifest);
std::filesystem::path local(const std::filesystem::path& root,std::string_view name);
std::string fingerprint(std::string_view bytes);
std::vector<size_t> checkImports(std::string_view bytes,const Metadata& meta);
} // namespace studio::render::modules::detail
