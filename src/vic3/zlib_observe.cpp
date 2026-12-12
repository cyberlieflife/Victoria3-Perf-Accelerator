#include "vic3/zlib_observe.h"

#include "common/function_hook.h"
#include "vic3/zlib_resolver.h"

#include "zlib-ng.h"

#include <atomic>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace vic3::zlib {

namespace {

constexpr unsigned long kNativeStreamMagic = 0x5A4E4731UL;

struct GameStream {
    const std::uint8_t* next_in;
    std::uint32_t avail_in;
    std::size_t total_in;
    std::uint8_t* next_out;
    std::uint32_t avail_out;
    std::size_t total_out;
    const char* msg;
    void* state;
    void* zalloc;
    void* zfree;
    void* opaque;
    int data_type;
    std::uint32_t adler;
    unsigned long reserved;
};

static_assert(sizeof(GameStream) == sizeof(zng_stream),
              "Victoria 3 and zlib-ng stream layouts must match");
static_assert(offsetof(GameStream, reserved) == offsetof(zng_stream, reserved),
              "Victoria 3 stream marker offset must match");

using DeflateInit2Fn = int (*)(void*, int, int, int, int, int, const char*, int);
using DeflateFn = int (*)(void*, int);
using DeflateResetFn = int (*)(void*);
using DeflateEndFn = int (*)(void*);

vic3::hook::FunctionHookManager g_hooks;
Mode g_mode = Mode::disabled;
int g_canary_level = -1;
DeflateInit2Fn g_original_init2 = nullptr;
DeflateFn g_original_deflate = nullptr;
DeflateResetFn g_original_reset = nullptr;
DeflateEndFn g_original_end = nullptr;
std::atomic<std::uint64_t> g_init_calls{0};
std::atomic<std::uint64_t> g_deflate_calls{0};
std::atomic<std::uint64_t> g_reset_calls{0};
std::atomic<std::uint64_t> g_end_calls{0};
std::atomic<std::uint64_t> g_native_init_calls{0};
std::atomic<std::uint64_t> g_native_init_failures{0};
std::atomic<std::uint64_t> g_native_deflate_calls{0};
std::atomic<std::uint64_t> g_native_reset_calls{0};
std::atomic<std::uint64_t> g_native_end_calls{0};
std::atomic<std::uint64_t> g_original_fallbacks{0};
std::atomic<int> g_first_level{INT_MAX};
std::atomic<int> g_first_window_bits{INT_MAX};
std::atomic<int> g_first_strategy{INT_MAX};

bool IsNativeStream(void* stream) {
    return stream != nullptr &&
           reinterpret_cast<GameStream*>(stream)->reserved == kNativeStreamMagic;
}

void RecordFallback() {
    g_original_fallbacks.fetch_add(1, std::memory_order_relaxed);
}

int HookDeflateInit2(void* stream, int level, int method, int window_bits,
                     int mem_level, int strategy, const char* version,
                     int stream_size) {
    if (g_init_calls.fetch_add(1, std::memory_order_relaxed) == 0) {
        g_first_level.store(level, std::memory_order_relaxed);
        g_first_window_bits.store(window_bits, std::memory_order_relaxed);
        g_first_strategy.store(strategy, std::memory_order_relaxed);
    }
    if (g_mode == Mode::canary && level == g_canary_level &&
        stream != nullptr && version != nullptr &&
        std::strcmp(version, "1.2.11") == 0 &&
        stream_size == static_cast<int>(sizeof(GameStream))) {
        g_native_init_calls.fetch_add(1, std::memory_order_relaxed);
        zng_stream* native_stream = reinterpret_cast<zng_stream*>(stream);
        const int result = zng_deflateInit2(native_stream, level, method,
                                           window_bits, mem_level, strategy);
        if (result == Z_OK) {
            reinterpret_cast<GameStream*>(stream)->reserved = kNativeStreamMagic;
        } else {
            g_native_init_failures.fetch_add(1, std::memory_order_relaxed);
        }
        return result;
    }
    if (g_mode == Mode::canary) {
        RecordFallback();
    }
    return g_original_init2(stream, level, method, window_bits, mem_level,
                            strategy, version, stream_size);
}

int HookDeflate(void* stream, int flush) {
    g_deflate_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary) {
        if (IsNativeStream(stream)) {
            g_native_deflate_calls.fetch_add(1, std::memory_order_relaxed);
            return zng_deflate(reinterpret_cast<zng_stream*>(stream), flush);
        }
        RecordFallback();
    }
    return g_original_deflate(stream, flush);
}

int HookDeflateReset(void* stream) {
    g_reset_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary) {
        if (IsNativeStream(stream)) {
            g_native_reset_calls.fetch_add(1, std::memory_order_relaxed);
            return zng_deflateReset(reinterpret_cast<zng_stream*>(stream));
        }
        RecordFallback();
    }
    return g_original_reset(stream);
}

int HookDeflateEnd(void* stream) {
    g_end_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary) {
        if (IsNativeStream(stream)) {
            g_native_end_calls.fetch_add(1, std::memory_order_relaxed);
            const int result =
                zng_deflateEnd(reinterpret_cast<zng_stream*>(stream));
            if (stream != nullptr) {
                reinterpret_cast<GameStream*>(stream)->reserved = 0;
            }
            return result;
        }
        RecordFallback();
    }
    return g_original_end(stream);
}

const Resolution* FindResolution(const std::vector<Resolution>& resolutions,
                                 std::string_view name) {
    for (const auto& resolution : resolutions) {
        if (resolution.name == name) {
            return &resolution;
        }
    }
    return nullptr;
}

bool HasSingleTarget(const Resolution* resolution) {
    return resolution != nullptr && resolution->rvas.size() == 1;
}

}  // namespace

ObserveStatus StartBridge(const void* image, Mode mode, int canary_level) {
    ObserveStatus status{};
    status.mode = mode;
    if (mode == Mode::disabled || image == nullptr) {
        return status;
    }

    const auto resolutions = ResolveFunctions(image, true);
    const Resolution* init2 = FindResolution(resolutions, "deflateInit2_");
    const Resolution* deflate = FindResolution(resolutions, "deflate");
    const Resolution* reset = FindResolution(resolutions, "deflateReset");
    const Resolution* end = FindResolution(resolutions, "deflateEnd");
    if (!HasSingleTarget(init2) || !HasSingleTarget(deflate) ||
        !HasSingleTarget(reset) || !HasSingleTarget(end)) {
        return status;
    }
    status.resolved = true;
    g_mode = mode;
    g_canary_level = canary_level;

    const auto* base = static_cast<const std::uint8_t*>(image);
    if (!g_hooks.Initialize() ||
        !g_hooks.Create(const_cast<std::uint8_t*>(base) + init2->rvas.front(),
                        reinterpret_cast<void*>(&HookDeflateInit2),
                        reinterpret_cast<void**>(&g_original_init2)) ||
        !g_hooks.Create(const_cast<std::uint8_t*>(base) + deflate->rvas.front(),
                        reinterpret_cast<void*>(&HookDeflate),
                        reinterpret_cast<void**>(&g_original_deflate)) ||
        !g_hooks.Create(const_cast<std::uint8_t*>(base) + reset->rvas.front(),
                        reinterpret_cast<void*>(&HookDeflateReset),
                        reinterpret_cast<void**>(&g_original_reset)) ||
        !g_hooks.Create(const_cast<std::uint8_t*>(base) + end->rvas.front(),
                        reinterpret_cast<void*>(&HookDeflateEnd),
                        reinterpret_cast<void**>(&g_original_end)) ||
        !g_hooks.Enable()) {
        g_hooks.Uninstall();
        g_original_init2 = nullptr;
        g_original_deflate = nullptr;
        g_original_reset = nullptr;
        g_original_end = nullptr;
        g_mode = Mode::disabled;
        return status;
    }

    status.installed = true;
    return status;
}

void StopBridge() {
    g_hooks.Uninstall();
    g_original_init2 = nullptr;
    g_original_deflate = nullptr;
    g_original_reset = nullptr;
    g_original_end = nullptr;
    g_mode = Mode::disabled;
    g_canary_level = -1;
}

ObserveSnapshot GetObserveSnapshot() {
    return ObserveSnapshot{
        g_mode,
        g_first_level.load(std::memory_order_relaxed),
        g_first_window_bits.load(std::memory_order_relaxed),
        g_first_strategy.load(std::memory_order_relaxed),
        g_init_calls.load(std::memory_order_relaxed),
        g_deflate_calls.load(std::memory_order_relaxed),
        g_reset_calls.load(std::memory_order_relaxed),
        g_end_calls.load(std::memory_order_relaxed),
        g_native_init_calls.load(std::memory_order_relaxed),
        g_native_init_failures.load(std::memory_order_relaxed),
        g_native_deflate_calls.load(std::memory_order_relaxed),
        g_native_reset_calls.load(std::memory_order_relaxed),
        g_native_end_calls.load(std::memory_order_relaxed),
        g_original_fallbacks.load(std::memory_order_relaxed),
    };
}

}  // namespace vic3::zlib

extern "C" void WINAPI Vic3PerfGetCompressionTelemetry(
    vic3::zlib::ObserveSnapshot* snapshot) {
    if (snapshot != nullptr) {
        *snapshot = vic3::zlib::GetObserveSnapshot();
    }
}
