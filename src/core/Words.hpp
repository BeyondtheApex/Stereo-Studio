#pragma once
#include <filesystem>
#include <cstdint>
#include <vector>
#include <string_view>
namespace studio {
// Preserve the logical path in documents. Use the extended Windows spelling
// only when accessing deep, content-addressed module stores on disk.
std::filesystem::path moduleFilePath(const std::filesystem::path&);
std::vector<uint32_t> readShader(const std::filesystem::path&,std::string_view expected,std::string_view name);
std::vector<uint32_t> readWordFile(const std::filesystem::path&,std::string_view digest,
                                   std::string_view name,uint32_t words);
}
