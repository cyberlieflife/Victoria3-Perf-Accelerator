#include "common/pattern_scan.h"

#include <cctype>
#include <sstream>
#include <string>

namespace vic3::scan {

std::optional<Pattern> Pattern::Parse(std::string_view text) {
    Pattern pattern;
    std::istringstream stream{std::string(text)};
    std::string token;
    while (stream >> token) {
        if (token == "?" || token == "??") {
            pattern.bytes_.push_back(0);
            pattern.wildcard_.push_back(true);
            continue;
        }
        if (token.size() != 2 ||
            !std::isxdigit(static_cast<unsigned char>(token[0])) ||
            !std::isxdigit(static_cast<unsigned char>(token[1]))) {
            return std::nullopt;
        }
        pattern.bytes_.push_back(static_cast<std::uint8_t>(std::stoi(token, nullptr, 16)));
        pattern.wildcard_.push_back(false);
    }
    if (pattern.bytes_.empty()) {
        return std::nullopt;
    }
    return pattern;
}

bool Pattern::Empty() const {
    return bytes_.empty();
}

size_t Pattern::Size() const {
    return bytes_.size();
}

bool Pattern::Matches(const std::uint8_t* data) const {
    for (size_t index = 0; index < bytes_.size(); ++index) {
        if (!wildcard_[index] && data[index] != bytes_[index]) {
            return false;
        }
    }
    return true;
}

std::optional<std::uintptr_t> FindFirst(std::uintptr_t begin, std::uintptr_t end, const Pattern& pattern) {
    const auto matches = FindAll(begin, end, pattern, 1);
    if (matches.empty()) {
        return std::nullopt;
    }
    return matches.front();
}

std::vector<std::uintptr_t> FindAll(std::uintptr_t begin, std::uintptr_t end, const Pattern& pattern,
                                    size_t max_matches) {
    std::vector<std::uintptr_t> matches;
    if (pattern.Empty() || end <= begin || end - begin < pattern.Size()) {
        return matches;
    }
    const std::uintptr_t last = end - pattern.Size();
    for (std::uintptr_t address = begin; address <= last; ++address) {
        if (pattern.Matches(reinterpret_cast<const std::uint8_t*>(address))) {
            matches.push_back(address);
            if (matches.size() >= max_matches) {
                break;
            }
        }
    }
    return matches;
}

}  // namespace vic3::scan
