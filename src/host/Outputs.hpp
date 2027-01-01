#pragma once
#include "gpu/OutputAdapter.hpp"
#include "Window.hpp"

namespace studio::host {
OutputAdapter windowOutput(Present&,std::string_view name={},Present::Wait mode=Present::Wait::Required);
OutputAdapter projectionOutput(XrHost&,std::string_view name={});
}
