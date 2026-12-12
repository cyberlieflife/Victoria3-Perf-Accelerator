#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vic3::test {

bool LegacyInflate(const std::uint8_t* compressed, std::size_t compressed_size,
                   std::size_t expected_size, int window_bits,
                   std::vector<std::uint8_t>& output, std::uint32_t& adler);

bool LegacyDeflate(const std::vector<std::uint8_t>& input, int level,
                   std::vector<std::uint8_t>& output);

}  // namespace vic3::test
