#pragma once
#include "Stream.hpp"

namespace studio::host::bindings {
// A texture table has a common upload point but each port owns its own pages.
// Image files are decoded on admission. No file IO runs during display.
class Images final {
    struct State;
    std::unique_ptr<State> state;
public:
    Images(Registry&,std::span<const wire::RendererImage>);
    ~Images();
    Images(const Images&)=delete;
    size_t activate(Device&,const Images* previous={});
    void sample(Frame,const render::Sample&);
    void report(std::ostream&)const;
};
}
