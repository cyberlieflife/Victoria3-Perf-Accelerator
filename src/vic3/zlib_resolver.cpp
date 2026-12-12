#include "vic3/zlib_resolver.h"

#include "common/pattern_scan.h"
#include "common/pe_image.h"

#include <algorithm>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace vic3::zlib {

namespace {

struct Spec {
    std::string_view name;
    std::uint32_t expected_size;
    std::string_view pattern;
    bool allow_multiple;
};

constexpr Spec kSpecs[] = {
    {
        "deflate",
        171,
        "40 53 57 41 54 48 83 EC ?? 44 8B E2 48 8B F9 48 85 C9 0F 84 ?? ?? ?? ??",
        false,
    },
    {
        "deflateEnd",
        251,
        "48 89 5C 24 ?? 57 48 83 EC ?? 48 8B D9 48 85 C9 0F 84 ?? ?? ?? ??",
        false,
    },
    {
        "deflateInit2_",
        73,
        "40 53 57 41 54 41 56 41 57 48 83 EC ?? 48 8B 84 24 ?? ?? ?? ??",
        false,
    },
    {
        "deflateReset",
        117,
        "48 89 5C 24 ?? 57 48 83 EC ?? 48 8B F9 48 85 C9 0F 84 ?? ?? ?? ??",
        false,
    },
    {
        "inflate",
        6268,
        "89 54 24 ?? 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC ?? 8B FA 4C 8B E1 48 85 C9",
        false,
    },
    {
        "inflateEnd",
        114,
        "40 53 48 83 EC ?? 48 8B D9 48 85 C9 74 ?? 48 83 79 ?? ?? 74 ?? 4C 8B 41",
        false,
    },
    {
        "inflateInit2_",
        62,
        "40 53 57 48 83 EC 28 8B FA 48 8B D9 4D 85 C0 0F 84 ?? ?? ?? ?? 41 80 38 31",
        false,
    },
    {
        "inflateReset",
        182,
        "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 8B DA 48 8B F9",
        false,
    },
    {
        "adler32",
        963,
        "48 83 EC ?? 4D 8B D8 44 8B D1 41 C1 EA ?? 4C 8B CA 44 89 54 24 ??",
        false,
    },
    {
        "inflate_fast",
        1232,
        "48 89 4C 24 ?? 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC ?? 4C 8B 69",
        false,
    },
};

}  // namespace

bool Resolution::Resolved() const {
    return rvas.size() == 1;
}

std::vector<Resolution> ResolveFunctions(const void* image, bool loaded) {
    std::vector<Resolution> result;
    pe::SectionRange text{};
    if (!pe::GetSection(image, loaded, ".text", text)) {
        return result;
    }

    std::unordered_map<std::uint32_t, std::uint32_t> function_ends;
    for (const auto& function : pe::EnumerateFunctions(image, loaded)) {
        function_ends.emplace(function.begin_rva, function.end_rva);
    }

    for (const auto& spec : kSpecs) {
        Resolution resolution{std::string(spec.name), spec.expected_size, {}};
        const auto pattern = scan::Pattern::Parse(spec.pattern);
        if (!pattern.has_value()) {
            result.push_back(std::move(resolution));
            continue;
        }
        const auto matches = scan::FindAll(
            reinterpret_cast<std::uintptr_t>(text.data),
            reinterpret_cast<std::uintptr_t>(text.data) + text.size,
            *pattern,
            spec.allow_multiple ? 8 : 64);
        for (const std::uintptr_t match : matches) {
            const std::uint32_t rva = text.rva +
                static_cast<std::uint32_t>(match - reinterpret_cast<std::uintptr_t>(text.data));
            const auto iterator = function_ends.find(rva);
            if (iterator != function_ends.end() &&
                iterator->second - rva == spec.expected_size) {
                resolution.rvas.push_back(rva);
            }
        }
        result.push_back(std::move(resolution));
    }
    return result;
}

}  // namespace vic3::zlib
