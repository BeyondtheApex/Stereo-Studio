#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace studio::render::modules {
struct Binary {
    std::string file;
    std::string sha256;
    // Empty for bundled DLLs. Otherwise the name of the environment variable
    // supplying an absolute directory on the target machine.
    std::string external;
};

struct Metadata {
    std::string name;
    std::uint32_t abi{},contract{},configVersion{};
    std::string implementation;
    std::string viewMode;
    std::uint32_t maxBatch{};
    bool history{},submitted{},opaqueWin32{};
    std::vector<std::string> requirements;
    Binary library;
    std::vector<Binary> dependencies;
    std::string manifestDigest; // Exact bytes, for receipts.
    std::string identity;       // Content and interface, independent of location.
};

// Paths are relative to the document, never to the host executable. This
// query reads only the selected manifest. It does not load or inspect a DLL.
Metadata describe(const std::filesystem::path& root,std::string_view manifest,
                  std::uint32_t contract,std::uint32_t configVersion);

class Library final:public Metadata {
    struct Image;
    std::shared_ptr<Image> owner;
    Library(Metadata,std::shared_ptr<Image>,void*);
    friend std::shared_ptr<const Library> load(const std::filesystem::path&,std::string_view,
                                               std::uint32_t,std::uint32_t);
public:
    // The caller validates the C table before creating an instance. Keep the
    // library alive through the last callback, in-flight command and teardown.
    void* const entry;
};

// Cold activation only. Compatible replacements may coexist at the same
// project path. An old installation stays callable until its last lease ends.
std::shared_ptr<const Library> load(const std::filesystem::path& root,std::string_view manifest,
                                    std::uint32_t contract,std::uint32_t configVersion);
} // namespace studio::render::modules
