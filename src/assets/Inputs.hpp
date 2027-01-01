#pragma once
#include "core/Digest.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <map>
#include <span>
#include <vector>

namespace studio::assets {
// Metadata is a change hint. It never proves that two inputs have equal bytes.
struct FileState {
    std::uint64_t bytes{},index{};
    std::int64_t modified{},changed{};
    std::uint32_t volume{};
    bool operator==(const FileState&) const=default;
};
std::optional<FileState> inspect(const std::filesystem::path&);

struct FileVersion {
    std::filesystem::path path;
    FileState state;
    Digest content;
    bool operator==(const FileVersion&) const=default;
};

class Inputs {
    std::vector<FileVersion> sources;
public:
    // Hash exactly the owned bytes returned to the decoder. The ledger
    // outlives temporary import buffers, not file handles or borrowed spans.
    std::vector<std::uint8_t> read(const std::filesystem::path&,std::size_t limit,
                                  const std::filesystem::path& logical={});
    std::span<const FileVersion> files() const {return sources;}
    bool unchanged() const;
    bool matches() const;
    bool operator==(const Inputs&) const=default;
};

// The active world keeps a read-only set. Only the observer's private
// copy advances its stamps, including failed and missing versions.
class WatchList {
    struct Observed {
        std::optional<FileState> state;
        bool error{};
        std::optional<Digest> content;
        bool operator==(const Observed&) const=default;
    };
    std::map<std::filesystem::path,Observed> entries;
public:
    void add(const std::filesystem::path&,std::optional<FileState>);
    void add(const Inputs&);
    bool poll();
    std::vector<std::filesystem::path> paths()const{
        std::vector<std::filesystem::path> paths;
        paths.reserve(entries.size());
        for(const auto& [path,observed]:entries)paths.push_back(path);
        return paths;
    }
    // Compare two admitted dependency sets without reading files on the owner.
    bool operator==(const WatchList&) const=default;
    std::size_t size() const {return entries.size();}
};
} // namespace studio::assets
