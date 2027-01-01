#pragma once
#include <filesystem>
#include <iomanip>
#include <string>
#include <string_view>
namespace studio {
// Windows path.string() and ostream << path may use a legacy system
// code page. Keep native paths for I/O and UTF-8 bytes for text boundaries.
inline std::string pathText(const std::filesystem::path& path){
    const auto text=path.u8string();
    return {reinterpret_cast<const char*>(text.data()),text.size()};
}
inline std::filesystem::path utf8Path(std::string_view text){
    return std::filesystem::path(std::u8string(text.begin(),text.end()));
}
} // namespace studio
