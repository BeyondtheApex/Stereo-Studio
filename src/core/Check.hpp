#pragma once
#include <stdexcept>
#include <string>
namespace studio {
// Construct the owned diagnostic only on failure. Literal checks dominate the frame path.
inline void ensure(bool value,const char* reason){if(!value) throw std::runtime_error(reason);}
inline void ensure(bool value,const std::string& reason){if(!value) throw std::runtime_error(reason);}
} // namespace studio
