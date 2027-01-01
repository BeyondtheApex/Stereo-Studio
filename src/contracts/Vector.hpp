#pragma once
#include <array>
#include <cstddef>
#include <glm/glm.hpp>

namespace studio {
template<std::size_t N> auto vectorOf(const std::array<float,N>& v){
    glm::vec<int(N),float> result{};
    for(std::size_t i=0;i<N;++i)result[int(i)]=v[i];
    return result;
}
}
