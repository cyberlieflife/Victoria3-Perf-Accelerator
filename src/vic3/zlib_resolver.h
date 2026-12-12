#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vic3::zlib {

struct Resolution {
    std::string name;
    std::uint32_t expected_size = 0;
    std::vector<std::uint32_t> rvas;
    bool AllowMultiple() const;
    bool Resolved() const;
};

std::vector<Resolution> ResolveFunctions(const void* image, bool loaded);

}  // namespace vic3::zlib
