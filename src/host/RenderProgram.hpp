#pragma once
#include "RenderSources.hpp"

namespace studio {
namespace assets {class WatchList;}
struct Options;
struct XrHost;
namespace wire {struct HostSurfaces;}
namespace host {
class Displays;
struct RenderProgram {
    render::Session::Prepared package;
    std::unique_ptr<RenderSources> sources;
    const RenderBinding* binding{};
    const PhysicsProvider* solver{};
};
RenderProgram checkRenderer(const Options&,render::Session::Prepared,const RenderBinding*,const PhysicsProvider*,
                            assets::WatchList* readerInputs=nullptr);
void checkTargets(const Options&,const render::Session::Prepared&,const wire::HostSurfaces*);
int runRenderer(Device&,const Options&,RenderProgram&,Displays&,XrHost*,std::string_view);
}
}
