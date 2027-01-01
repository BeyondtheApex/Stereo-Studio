#pragma once
#include "host/RenderSources.hpp"
namespace studio::assets {class WatchList;}

namespace studio::host::bindings {
std::unique_ptr<RenderSources> prepare(const render::Session::Prepared&,const SourceSchedule&,
                                       const std::filesystem::path& file,assets::WatchList* readerInputs);
size_t activateReplacement(Device&,RenderSources& candidate,RenderSources& previous);
}
