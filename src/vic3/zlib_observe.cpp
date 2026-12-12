#include "vic3/zlib_observe.h"

#include "common/function_hook.h"
#include "vic3/zlib_resolver.h"

#include <atomic>
#include <cstdint>
#include <string_view>

namespace vic3::zlib {

namespace {

using DeflateInit2Fn = int (*)(void*, int, int, int, int, int, const char*, int);
using DeflateFn = int (*)(void*, int);
using DeflateResetFn = int (*)(void*);
using DeflateEndFn = int (*)(void*);

vic3::hook::FunctionHookManager g_hooks;
DeflateInit2Fn g_original_init2 = nullptr;
DeflateFn g_original_deflate = nullptr;
DeflateResetFn g_original_reset = nullptr;
DeflateEndFn g_original_end = nullptr;
std::atomic<std::uint64_t> g_init_calls{0};
std::atomic<std::uint64_t> g_deflate_calls{0};
std::atomic<std::uint64_t> g_reset_calls{0};
std::atomic<std::uint64_t> g_end_calls{0};

int HookDeflateInit2(void* stream, int level, int method, int window_bits,
                     int mem_level, int strategy, const char* version,
                     int stream_size) {
    g_init_calls.fetch_add(1, std::memory_order_relaxed);
    return g_original_init2(stream, level, method, window_bits, mem_level,
                            strategy, version, stream_size);
}

int HookDeflate(void* stream, int flush) {
    g_deflate_calls.fetch_add(1, std::memory_order_relaxed);
    return g_original_deflate(stream, flush);
}

int HookDeflateReset(void* stream) {
    g_reset_calls.fetch_add(1, std::memory_order_relaxed);
    return g_original_reset(stream);
}

int HookDeflateEnd(void* stream) {
    g_end_calls.fetch_add(1, std::memory_order_relaxed);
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

ObserveStatus StartObserve(const void* image, bool enabled) {
    ObserveStatus status{};
    if (!enabled || image == nullptr) {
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
        return status;
    }

    status.installed = true;
    return status;
}

void StopObserve() {
    g_hooks.Uninstall();
    g_original_init2 = nullptr;
    g_original_deflate = nullptr;
    g_original_reset = nullptr;
    g_original_end = nullptr;
}

ObserveSnapshot GetObserveSnapshot() {
    return ObserveSnapshot{
        g_init_calls.load(std::memory_order_relaxed),
        g_deflate_calls.load(std::memory_order_relaxed),
        g_reset_calls.load(std::memory_order_relaxed),
        g_end_calls.load(std::memory_order_relaxed),
    };
}

}  // namespace vic3::zlib

extern "C" void WINAPI Vic3PerfGetCompressionTelemetry(
    vic3::zlib::ObserveSnapshot* snapshot) {
    if (snapshot != nullptr) {
        *snapshot = vic3::zlib::GetObserveSnapshot();
    }
}
