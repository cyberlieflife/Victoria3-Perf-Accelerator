#include "common/pe_image.h"
#include "common/pattern_scan.h"
#include "common/function_hook.h"
#include "common/cpu_topology.h"
#include "plugin/critical_section_tune.h"
#include "plugin/process_tune.h"
#include "plugin/task_scheduler.h"
#include "tests/zlib_legacy.h"
#include "vic3/zlib_observe.h"

#include "zlib-ng.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstring>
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

void TestTopologyPolicy(const vic3::cpu::Topology& topology) {
    const uint32_t performance_lanes =
        static_cast<uint32_t>(topology.performance_processors.size());
    const uint32_t efficiency_lanes =
        static_cast<uint32_t>(topology.efficiency_processors.size());
    Expect(vic3::process::DefaultTopologyWorkerLimit(topology) ==
               performance_lanes + efficiency_lanes,
           "default worker budget covers all logical task lanes");
    Expect(vic3::process::MainThreadReservedWorkerLimit(topology) ==
               (performance_lanes > 1 ? performance_lanes - 1 + efficiency_lanes
                                      : performance_lanes + efficiency_lanes),
           "main-thread budget reserves one performance slot");
}

void TestCompactTaskPlacement() {
    vic3::cpu::Topology topology{};
    topology.cores = {
        {0, 1, vic3::cpu::CoreKind::performance, {0, 1}},
        {2, 1, vic3::cpu::CoreKind::performance, {2, 3}},
        {4, 1, vic3::cpu::CoreKind::efficiency, {4, 5}},
    };
    topology.max_efficiency_class = 1;
    topology.performance_processors = {0, 1, 2, 3};
    topology.efficiency_processors = {4, 5};
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 0, false) == 2,
           "default placement retains the first P-core lane");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 1, false) == 1,
           "default placement rotates across physical cores");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 2, false) == 3,
           "default placement uses SMT siblings after physical cores");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 3, false) == 4,
           "normal workers overflow to idle efficiency lanes");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 4, false) == 5,
           "efficiency overflow rotates across available lanes");
    vic3::cpu::Topology one_lane{};
    one_lane.cores = {
        {0, 1, vic3::cpu::CoreKind::performance, {0}},
        {2, 1, vic3::cpu::CoreKind::performance, {2}},
    };
    one_lane.performance_processors = {0, 2};
    Expect(vic3::process::SelectNormalTaskProcessor(one_lane, 0, false) == 2,
           "single-lane policy avoids the reserved main-thread core");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 0, true) == 0,
           "compact placement starts from the first physical lane");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 1, true) == 2,
           "compact placement rotates groups by physical core");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 2, true) == 0,
           "compact placement wraps groups after the last core");
}

void TestTopologyClassification(vic3::cpu::Topology topology) {
    topology.cores = {
        {0, 0, vic3::cpu::CoreKind::unknown, {0, 1}},
        {2, 1, vic3::cpu::CoreKind::unknown, {2, 3}},
        {4, 1, vic3::cpu::CoreKind::unknown, {4, 5}},
    };
    topology.max_efficiency_class = 1;
    topology.performance_processors.clear();
    topology.efficiency_processors.clear();
    vic3::cpu::ClassifyCores(topology);
    Expect(vic3::cpu::ProcessorCount(topology, vic3::cpu::CoreKind::efficiency) == 1,
           "lower efficiency classes are efficiency cores");
    Expect(vic3::cpu::ProcessorCount(topology, vic3::cpu::CoreKind::performance) == 2,
           "highest efficiency class is the performance tier");
    Expect(topology.performance_processors.size() == 4,
           "performance topology retains all logical processors");
    const auto spread = vic3::cpu::SpreadLogicalProcessors(
        topology, vic3::cpu::CoreKind::performance);
    Expect(spread.size() == 4 && spread[0] == 2 && spread[1] == 4 &&
               spread[2] == 3 && spread[3] == 5,
           "SMT sibling lanes follow physical-core spread");
    const auto efficiency_spread = vic3::cpu::SpreadLogicalProcessors(
        topology, vic3::cpu::CoreKind::efficiency);
    Expect(efficiency_spread.size() == 2 && efficiency_spread[0] == 0 &&
               efficiency_spread[1] == 1,
           "efficiency lanes also follow physical-core spread");
}

void TestCpuTopology() {
    const auto topology = vic3::cpu::Inspect();
    Expect(!topology.empty(), "CPU topology is available");
    Expect(vic3::cpu::ProcessorCount(topology, vic3::cpu::CoreKind::performance) == 4,
           "hybrid topology identifies four performance cores");
    Expect(vic3::cpu::ProcessorCount(topology, vic3::cpu::CoreKind::efficiency) == 8,
           "hybrid topology identifies eight efficiency cores");
    Expect(topology.performance_processors.size() == 8,
           "performance topology retains both SMT lanes");
    TestTopologyClassification(topology);
    TestTopologyPolicy(topology);
}

void TestSyntheticTopologyPolicy() {
    vic3::cpu::Topology topology{};
    topology.cores.resize(12);
    topology.cores.assign(12, {});
    for (int i = 0; i < 4; ++i) {
        topology.cores[i].kind = vic3::cpu::CoreKind::performance;
        topology.cores[i].logical_processors = {static_cast<uint32_t>(i * 2),
                                                static_cast<uint32_t>(i * 2 + 1)};
    }
    for (int i = 4; i < 12; ++i) {
        topology.cores[i].kind = vic3::cpu::CoreKind::efficiency;
        topology.cores[i].logical_processors = {static_cast<uint32_t>(i)};
    }
    for (int i = 0; i < 8; ++i) topology.performance_processors.push_back(i);
    for (int i = 4; i < 12; ++i) topology.efficiency_processors.push_back(i);
    TestTopologyPolicy(topology);
}

void TestTaskClassification() {
    Expect(vic3::scheduler::ClassifyWorker(L"Task_P_N 1") ==
               vic3::scheduler::WorkerKind::normal,
           "Task_P_N is a normal task worker");
    Expect(vic3::scheduler::ClassifyWorker(L"Task_N 3") ==
               vic3::scheduler::WorkerKind::normal,
           "Task_N is a normal task worker");
    Expect(vic3::scheduler::ClassifyWorker(L"Task_P_BN 1") ==
               vic3::scheduler::WorkerKind::low_priority,
           "Task_P_BN is a low-priority task worker");
    Expect(vic3::scheduler::ClassifyWorker(L"Task_BN 3") ==
               vic3::scheduler::WorkerKind::low_priority,
           "Task_BN is a low-priority task worker");
    Expect(vic3::scheduler::ClassifyWorker(L"Task_Render") ==
               vic3::scheduler::WorkerKind::none,
           "render workers stay outside task steering");
    Expect(vic3::scheduler::ClassifyWorker(L"Worker_Priority_Queue") ==
               vic3::scheduler::WorkerKind::low_priority,
           "priority marker is recognized without a prefix allocation");
    Expect(vic3::scheduler::ClassifyWorker(L"Worker_NoMatch") ==
               vic3::scheduler::WorkerKind::none,
           "unrelated worker names remain ignored");
}

void TestCriticalSectionTune() {
    vic3::sync::Config config{};
    config.spin_count = 8192;
    const auto status = vic3::sync::Initialize(config);
    Expect(status.spin_count == 8192,
           "critical-section tune reports its spin count");
    Expect(status.initialize_hooked,
           "plain critical-section initialization is hooked");
    Expect(status.initialize_ex_hooked,
           "extended critical-section initialization is hooked");

    const std::uint64_t before = vic3::sync::GetStatus().sections_tuned;
    CRITICAL_SECTION section{};
    InitializeCriticalSection(&section);
    EnterCriticalSection(&section);
    LeaveCriticalSection(&section);
    DeleteCriticalSection(&section);
    const std::uint64_t plain_after = vic3::sync::GetStatus().sections_tuned;
    Expect(plain_after > before, "plain critical sections receive the tune");

    InitializeCriticalSectionEx(&section, 1, 0);
    EnterCriticalSection(&section);
    LeaveCriticalSection(&section);
    DeleteCriticalSection(&section);
    const std::uint64_t extended_after = vic3::sync::GetStatus().sections_tuned;
    Expect(extended_after > plain_after, "extended critical sections receive the tune");
    vic3::sync::Shutdown();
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
        vic3::zlib::StartBridge(image, vic3::zlib::Mode::canary, 1);
    Expect(status.resolved, "Victoria 3 zlib bridge resolves its targets");
    Expect(status.installed, "Victoria 3 zlib bridge installs function detours");
    std::vector<std::uint8_t> data(4096, 0x41);
    std::vector<std::uint8_t> compressed(data.size() * 2 + 1024);
    std::size_t compressed_size = 0;
    Expect(vic3::zlib::TestCompressionRoundTrip(data.data(), data.size(),
                                                compressed.data(), compressed.size(),
                                                &compressed_size),
           "Victoria 3 zlib canary round trip succeeds");
    compressed.resize(compressed_size);
    std::vector<std::uint8_t> decoded;
    std::uint32_t decoded_adler = 0;
    Expect(vic3::test::LegacyInflate(compressed.data(), compressed.size(),
                                    data.size(), 15, decoded, decoded_adler),
           "zlib 1.2.11 decodes the Victoria 3 canary stream");
    Expect(decoded == data, "Victoria 3 canary stream preserves plaintext");
    const auto snapshot = vic3::zlib::GetObserveSnapshot();
    Expect(snapshot.native_init_calls == 1, "canary counts the compressed stream");
    Expect(snapshot.native_end_calls == 1, "canary releases the compressed stream");
    Expect(vic3::zlib::TestDecompressionRoundTrip(compressed.data(),
                                                  compressed.size(), &decoded),
           "Victoria 3 zlib canary decodes through the read bridge");
    Expect(decoded == data, "read bridge preserves Victoria 3 plaintext");
    const auto read_snapshot = vic3::zlib::GetObserveSnapshot();
    Expect(read_snapshot.native_inflate_init_calls == 1,
           "read bridge counts the native inflate stream");
    Expect(read_snapshot.native_inflate_end_calls == 1,
           "read bridge releases the native inflate stream");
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

bool LoadVictoriaSaveGameState(std::vector<std::uint8_t>& gamestate,
                              std::size_t& compressed_size) {
    // The .v3 file starts with engine metadata followed by a ZIP gamestate.
    const wchar_t* save_path =
        L"D:\\cyber\\Documents\\Paradox Interactive\\Victoria 3\\save games\\autosave.v3";
    HANDLE file = CreateFileW(save_path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    std::vector<std::uint8_t> save(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL success = ReadFile(file, save.data(), static_cast<DWORD>(save.size()),
                                  &read, nullptr) != FALSE;
    CloseHandle(file);
    if (!success || read != save.size()) {
        return false;
    }

    const std::uint8_t zip_start[] = {0x50, 0x4B, 0x03, 0x04, 0x14, 0x00,
                                      0x00, 0x00, 0x08, 0x00};
    const auto first = std::search(save.begin(), save.end(), std::begin(zip_start),
                                   std::end(zip_start));
    if (first == save.end()) {
        std::fputs("save parser: ZIP local header not found\n", stderr);
        return false;
    }
    const size_t zip_offset = static_cast<size_t>(std::distance(save.begin(), first));
    const std::uint8_t raw_signature[] = {0x50, 0x4B, 0x01, 0x02};
    const auto raw = std::search(save.begin() + (save.size() - 256), save.end(),
                                 std::begin(raw_signature), std::end(raw_signature));
    if (raw == save.end()) {
        std::fputs("save parser: ZIP central directory not found\n", stderr);
        return false;
    }
    const size_t raw_offset = static_cast<size_t>(std::distance(save.begin(), raw));
    const auto read_u32 = [&save](size_t offset) {
        std::uint32_t value = 0;
        std::memcpy(&value, save.data() + offset, sizeof(value));
        return value;
    };
    const size_t name_offset = raw_offset + 46;
    if (name_offset + 9 > save.size() ||
        std::string_view(reinterpret_cast<const char*>(save.data() + name_offset), 9) !=
            "gamestate") {
        std::fputs("save parser: gamestate name mismatch\n", stderr);
        return false;
    }
    const size_t local_offset = zip_offset + read_u32(raw_offset + 42);
    compressed_size = read_u32(raw_offset + 20);
    const size_t local_name_length =
        static_cast<size_t>(save[local_offset + 26]) |
        (static_cast<size_t>(save[local_offset + 27]) << 8);
    const size_t local_extra_length =
        static_cast<size_t>(save[local_offset + 28]) |
        (static_cast<size_t>(save[local_offset + 29]) << 8);
    const size_t data_offset = local_offset + 30 + local_name_length + local_extra_length;
    if (local_offset < zip_offset || data_offset + compressed_size > raw_offset) {
        std::fprintf(stderr,
                     "save parser: bounds failed local=%zu zip=%zu data=%zu compressed=%zu raw=%zu\n",
                     local_offset, zip_offset, data_offset, compressed_size, raw_offset);
        return false;
    }
    if (local_name_length != 9 ||
        std::string_view(reinterpret_cast<const char*>(save.data() + local_offset + 30),
                         9) != "gamestate") {
        std::fputs("save parser: local entry name mismatch\n", stderr);
        return false;
    }
    return vic3::test::LegacyInflate(
        save.data() + data_offset, compressed_size, read_u32(raw_offset + 24), -15,
        gamestate, *reinterpret_cast<std::uint32_t*>(save.data() + data_offset));
}

void TestRealVictoriaSavePath() {
    std::vector<std::uint8_t> gamestate;
    std::size_t compressed_size = 0;
    if (!LoadVictoriaSaveGameState(gamestate, compressed_size)) {
        std::puts("Victoria 3 save is unavailable; real save test skipped");
        return;
    }
    Expect(!gamestate.empty(), "Victoria 3 gamestate is decoded");
    std::printf("real save gamestate=%zu bytes compressed=%zu bytes\n",
                gamestate.size(), compressed_size);

    std::vector<std::uint8_t> native_output;
    std::uint32_t adler = 0;
    Expect(CompressWithZlibNg(gamestate, 1, native_output, adler),
           "zlib-ng compresses the Victoria 3 gamestate");
    std::vector<std::uint8_t> decoded;
    std::uint32_t decoded_adler = 0;
    Expect(vic3::test::LegacyInflate(native_output.data(), native_output.size(),
                                    gamestate.size(), 15, decoded, decoded_adler),
           "zlib 1.2.11 inflates the zlib-ng gamestate");
    Expect(decoded == gamestate && decoded_adler == adler,
           "zlib-ng gamestate preserves plaintext and Adler-32");
}

}  // namespace

int wmain() {
    TestPatternScanner();
    TestPeInspection();
    TestCpuTopology();
    TestSyntheticTopologyPolicy();
    TestCompactTaskPlacement();
    TestTaskClassification();
    TestCriticalSectionTune();
    TestFunctionHook();
    TestVictoriaZlibBridge();
    TestLegacyInflateOfZlibNg();
    TestRealVictoriaSavePath();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d test(s) failed\n", g_failures);
        return 1;
    }
    std::puts("Victoria 3 compression and decompression bridge tests passed");
    std::puts("all tests passed");
    return 0;
}
