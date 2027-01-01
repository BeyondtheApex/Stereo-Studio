#pragma once
#include "contracts/generated/Outputs.hpp"
#include <filesystem>
#include <map>
#include <optional>
#include <utility>

namespace studio {
// Cold metadata, kept apart from compiled curves and the resource graph.
using StageFilters=std::map<std::string,wire::FilterInput>;
struct ShaderInterface {
    std::string module;
    std::vector<std::pair<std::string,uint32_t>> fields;
    std::optional<StageFilters> filters;
    const StageFilters& signatures()const{
        static const StageFilters empty;
        return filters?*filters:empty;
    }
};
void validateShaders(const ShaderInterface&,const std::filesystem::path&);
void saveShaders(const ShaderInterface&,const std::filesystem::path& source,const std::filesystem::path& dest);
}
