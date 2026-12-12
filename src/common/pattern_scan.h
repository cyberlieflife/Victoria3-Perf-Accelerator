#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace vic3::scan {

class Pattern {
public:
    static std::optional<Pattern> Parse(std::string_view text);

    bool Empty() const;

    size_t Size() const;

    bool Matches(const std::uint8_t* data) const;

private:
    std::vector<std::uint8_t> bytes_;
    std::vector<bool> wildcard_;
};

std::optional<std::uintptr_t> FindFirst(std::uintptr_t begin, std::uintptr_t end, const Pattern& pattern);

std::vector<std::uintptr_t> FindAll(std::uintptr_t begin, std::uintptr_t end, const Pattern& pattern,
                                    size_t max_matches);

}  // namespace vic3::scan
