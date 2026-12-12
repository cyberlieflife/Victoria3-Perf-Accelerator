#include "common/pe_image.h"
#include "common/pattern_scan.h"
#include "common/function_hook.h"
#include "tests/zlib_legacy.h"
#include "vic3/zlib_observe.h"

#include "zlib-ng.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int (*g_test_hook_original)(int) = nullptr;

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

void TestPatternScanner() {
    const auto pattern = vic3::scan::Pattern::Parse("48 8B ?? 89 05 ?? ?? ?? ??");
    Expect(pattern.has_value(), "pattern parses wildcards");
    std::uint8_t bytes[28]{};
    bytes[4] = 0x48;
    bytes[5] = 0x8B;
    bytes[6] = 0x12;
    bytes[7] = 0x89;
    bytes[8] = 0x05;
    bytes[12] = 0x48;
    bytes[13] = 0x8B;
    bytes[14] = 0x34;
    bytes[15] = 0x89;
    bytes[16] = 0x05;
    const auto found = vic3::scan::FindFirst(
        reinterpret_cast<std::uintptr_t>(bytes),
        reinterpret_cast<std::uintptr_t>(bytes) + sizeof(bytes),
        *pattern);
    Expect(found.has_value() && *found == reinterpret_cast<std::uintptr_t>(bytes) + 4,
           "pattern returns the first match");
    const auto matches = vic3::scan::FindAll(
        reinterpret_cast<std::uintptr_t>(bytes),
        reinterpret_cast<std::uintptr_t>(bytes) + sizeof(bytes),
        *pattern, 8);
    Expect(matches.size() == 2, "pattern returns all requested matches");

    const auto missing = vic3::scan::Pattern::Parse("DE AD BE EF");
    Expect(missing.has_value(), "literal pattern parses");
    const auto not_found = vic3::scan::FindFirst(
        reinterpret_cast<std::uintptr_t>(bytes),
        reinterpret_cast<std::uintptr_t>(bytes) + sizeof(bytes),
        *missing);
    Expect(!not_found.has_value(), "pattern reports no match");

    Expect(!vic3::scan::Pattern::Parse("GG 00").has_value(), "invalid hex is rejected");
}

void TestPeInspection() {
    vic3::pe::ModuleInfo image{};
    Expect(vic3::pe::InspectModule(GetModuleHandleW(nullptr), image),
           "current module has a valid PE header");
    Expect(image.machine == IMAGE_FILE_MACHINE_AMD64, "current module is amd64");
    Expect(image.image_size != 0, "image size is present");
}

__declspec(noinline) int TestHookTarget(int value) {
    return value + 1;
}

int TestHookDetour(int value) {
    return g_test_hook_original(value) + 10;
}

void TestFunctionHook() {
    volatile auto call_target = &TestHookTarget;
    Expect(call_target(5) == 6, "function hook target returns its baseline");
    vic3::hook::FunctionHookManager manager;
    Expect(manager.Initialize(), "function hook manager initializes");
    Expect(manager.Create(reinterpret_cast<void*>(&TestHookTarget),
                          reinterpret_cast<void*>(&TestHookDetour),
                          reinterpret_cast<void**>(&g_test_hook_original)),
           "function hook creates a trampoline");
    Expect(manager.Enable(), "function hook enables detour");
    Expect(call_target(5) == 16, "function hook redirects calls");
    Expect(g_test_hook_original(5) == 6, "function hook trampoline calls the original");
    manager.Uninstall();
    Expect(call_target(5) == 6, "function hook restores the original");
}

void TestVictoriaZlibBridge() {
    const wchar_t* executable =
        L"D:\\Steam\\steamapps\\common\\Victoria 3\\binaries\\victoria3.exe";
    HMODULE image = LoadLibraryExW(executable, nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (image == nullptr) {
        std::puts("Victoria 3 executable is unavailable; bridge host test skipped");
        return;
    }

    const auto status =
        vic3::zlib::StartBridge(image, vic3::zlib::Mode::observe, 1);
    Expect(status.resolved, "Victoria 3 zlib bridge resolves its targets");
    Expect(status.installed, "Victoria 3 zlib bridge installs function detours");
    vic3::zlib::StopBridge();
    FreeLibrary(image);
}

bool CompressWithZlibNg(const std::vector<std::uint8_t>& input, int level,
                        std::vector<std::uint8_t>& output, std::uint32_t& adler) {
    zng_stream stream{};
    if (zng_deflateInit2(&stream, level, Z_DEFLATED, 15, 8,
                         Z_DEFAULT_STRATEGY) != Z_OK) {
        return false;
    }
    output.assign(input.size() * 2 + 1024, 0);
    stream.next_in = input.data();
    stream.avail_in = static_cast<std::uint32_t>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<std::uint32_t>(output.size());

    int status = Z_OK;
    while (status == Z_OK) {
        status = zng_deflate(&stream, Z_FINISH);
    }
    const bool success = status == Z_STREAM_END;
    adler = stream.adler;
    const size_t produced = stream.total_out;
    zng_deflateEnd(&stream);
    if (success) {
        output.resize(produced);
    }
    return success;
}

void TestLegacyInflateOfZlibNg() {
    std::vector<std::uint8_t> mixed(131072);
    std::uint32_t state = 0x12345678;
    for (size_t index = 0; index < mixed.size(); ++index) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        mixed[index] = (index % 11 == 0)
            ? static_cast<std::uint8_t>(index)
            : static_cast<std::uint8_t>(state);
    }

    const std::vector<std::uint8_t> repetitive(65536, 0x41);
    const std::vector<std::uint8_t> empty;
    const std::vector<std::uint8_t>* streams[] = {&empty, &repetitive, &mixed};
    for (const auto* input : streams) {
        for (const int level : {-1, 1, 6, 9}) {
            std::vector<std::uint8_t> compressed;
            std::uint32_t adler = 0;
            Expect(CompressWithZlibNg(*input, level, compressed, adler),
                   "zlib-ng compresses a test stream");

            std::vector<std::uint8_t> decoded;
            std::uint32_t decoded_adler = 0;
            Expect(vic3::test::LegacyInflate(
                       compressed.data(), compressed.size(), input->size(), 15,
                       decoded, decoded_adler),
                   "zlib 1.2.11 inflates the zlib-ng stream");
            Expect(decoded == *input && decoded_adler == adler,
                   "legacy inflate preserves plaintext and Adler-32");
        }
    }

    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    const std::vector<std::uint8_t>* benchmark_inputs[] = {&repetitive, &mixed};
    const char* benchmark_names[] = {"repetitive", "mixed"};
    for (size_t input_index = 0; input_index < std::size(benchmark_inputs);
         ++input_index) {
        const auto& data = *benchmark_inputs[input_index];
        for (const int level : {-1, 1, 6, 9}) {
            std::vector<std::uint8_t> native_output;
            std::vector<std::uint8_t> legacy_output;
            Expect(CompressWithZlibNg(data, level, native_output, state),
                   "zlib-ng compression benchmark warms up");
            Expect(vic3::test::LegacyDeflate(data, level, legacy_output),
                   "zlib 1.2.11 compression benchmark warms up");

            std::vector<double> native_samples;
            std::vector<double> legacy_samples;
            native_samples.reserve(7);
            legacy_samples.reserve(7);
            for (int sample = 0; sample < 7; ++sample) {
                LARGE_INTEGER native_start{};
                LARGE_INTEGER native_end{};
                QueryPerformanceCounter(&native_start);
                CompressWithZlibNg(data, level, native_output, state);
                QueryPerformanceCounter(&native_end);
                native_samples.push_back(
                    static_cast<double>(native_end.QuadPart - native_start.QuadPart) /
                    static_cast<double>(frequency.QuadPart));

                LARGE_INTEGER legacy_start{};
                LARGE_INTEGER legacy_end{};
                QueryPerformanceCounter(&legacy_start);
                vic3::test::LegacyDeflate(data, level, legacy_output);
                QueryPerformanceCounter(&legacy_end);
                legacy_samples.push_back(
                    static_cast<double>(legacy_end.QuadPart - legacy_start.QuadPart) /
                    static_cast<double>(frequency.QuadPart));
            }
            std::sort(native_samples.begin(), native_samples.end());
            std::sort(legacy_samples.begin(), legacy_samples.end());
            const double native_seconds = native_samples[native_samples.size() / 2];
            const double legacy_seconds = legacy_samples[legacy_samples.size() / 2];
            const double mebibytes =
                static_cast<double>(data.size()) / (1024.0 * 1024.0);
            std::printf("compression input=%s level=%d median zlib-ng=%.1f MiB/s "
                        "zlib=%.1f MiB/s speedup=%.2fx\n",
                        benchmark_names[input_index], level, mebibytes / native_seconds,
                        mebibytes / legacy_seconds, legacy_seconds / native_seconds);
        }
    }
}

}  // namespace

int wmain() {
    TestPatternScanner();
    TestPeInspection();
    TestFunctionHook();
    TestVictoriaZlibBridge();
    TestLegacyInflateOfZlibNg();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d test(s) failed\n", g_failures);
        return 1;
    }
    std::puts("all tests passed");
    return 0;
}
