#include "tests/zlib_legacy.h"

#include "zlib.h"

#include <cstdio>

namespace vic3::test {

bool LegacyInflate(const std::uint8_t* compressed, std::size_t compressed_size,
                   std::size_t expected_size, int window_bits,
                   std::vector<std::uint8_t>& output, std::uint32_t& adler) {
    output.assign(expected_size + 1, 0);
    z_stream stream{};
    stream.next_in = const_cast<Bytef*>(compressed);
    stream.avail_in = static_cast<uInt>(compressed_size);
    int status = inflateInit2(&stream, window_bits);
    if (status != Z_OK) {
        std::fprintf(stderr, "legacy inflateInit2 failed: status=%d input=%zu\n",
                     status, compressed_size);
        return false;
    }

    stream.next_out = reinterpret_cast<Bytef*>(output.data());
    stream.avail_out = static_cast<uInt>(output.size());
    while (status == Z_OK) {
        status = inflate(&stream, Z_NO_FLUSH);
    }
    const bool success = status == Z_STREAM_END &&
                         stream.total_out == expected_size;
    if (!success) {
        std::fprintf(stderr,
                     "legacy inflate failed: status=%d input=%zu expected=%zu output=%zu "
                     "avail_in=%u avail_out=%u\n",
                     status, compressed_size, expected_size,
                     static_cast<size_t>(stream.total_out),
                     stream.avail_in, stream.avail_out);
    }
    adler = static_cast<std::uint32_t>(stream.adler);
    inflateEnd(&stream);
    output.resize(expected_size);
    return success;
}

bool LegacyDeflate(const std::vector<std::uint8_t>& input, int level,
                   std::vector<std::uint8_t>& output) {
    z_stream stream{};
    if (deflateInit2(&stream, level, Z_DEFLATED, 15, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
        return false;
    }
    output.assign(input.size() * 2 + 1024, 0);
    stream.next_in = const_cast<Bytef*>(input.data());
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = reinterpret_cast<Bytef*>(output.data());
    stream.avail_out = static_cast<uInt>(output.size());

    int status = Z_OK;
    while (status == Z_OK) {
        status = deflate(&stream, Z_FINISH);
    }
    const bool success = status == Z_STREAM_END;
    const size_t produced = static_cast<size_t>(stream.total_out);
    deflateEnd(&stream);
    if (success) {
        output.resize(produced);
    }
    return success;
}

}  // namespace vic3::test
