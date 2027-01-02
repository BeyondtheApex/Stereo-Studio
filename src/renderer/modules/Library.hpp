#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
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

struct PassInfo {
    std::string name;
    std::uint32_t abi{},contract{},configVersion{};
    std::string entryName;
    std::string viewMode;
    std::uint32_t maxBatch{};
    bool history{},submitted{},opaqueWin32{},named{};
    std::vector<std::string> requirements;
    std::string identity; // Selected pass and its package generation.
};

struct PackageInfo {
    std::string implementation;
    Binary library;
    std::vector<Binary> dependencies;
    std::string manifestDigest; // Exact bytes, for receipts.
    std::string packageIdentity; // Implementation and its dependency closure.
};

struct Metadata:PassInfo,PackageInfo {};

// Paths are relative to the document, never to the host executable. This
// query reads only the selected manifest. It does not load or inspect a DLL.
// A name is mandatory for v2, including packages with just one member.
Metadata describe(const std::filesystem::path& root,std::string_view manifest,
                  std::uint32_t contract,std::uint32_t configVersion,std::string_view name={});

class Library final:public Metadata {
    struct Image;
    std::shared_ptr<Image> owner;
    Library(Metadata,std::shared_ptr<Image>);
    friend class Activation;
    friend std::shared_ptr<const Library> load(const std::filesystem::path&,std::string_view,
                                               std::uint32_t,std::uint32_t,std::string_view);
public:
    // The caller validates the C table before creating an instance. Keep the
    // library alive through the last callback, in-flight command and teardown.
    void* const entry;
};

// Cold activation only. Compatible replacements may coexist at the same
// project path. An old installation stays callable until its last lease ends.
std::shared_ptr<const Library> load(const std::filesystem::path& root,std::string_view manifest,
                                    std::uint32_t contract,std::uint32_t configVersion,std::string_view name={});

// Shared by the recording and submission paths while installing one graph.
// Revalidate each selected installation once, even if its DLL serves both.
class Activation {
    std::map<std::string,std::shared_ptr<const Library>> opened;
    std::set<const Library::Image*> images;
public:
    std::shared_ptr<const Library> open(const std::filesystem::path& root,const std::string& manifest,
                                        const Metadata& planned);
    size_t size()const{return images.size();}
};
} // namespace studio::render::modules
