#include "vic3/zlib_observe.h"

#include "common/function_hook.h"
#include "vic3/zlib_resolver.h"

#include "zlib-ng.h"

#include <atomic>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vic3::zlib {

namespace {

struct GameStream {
    const std::uint8_t* next_in;
    std::uint32_t avail_in;
    std::uint32_t total_in;
    std::uint8_t* next_out;
    std::uint32_t avail_out;
    std::uint32_t total_out;
    const char* msg;
    void* state;
    void* zalloc;
    void* zfree;
    void* opaque;
    int data_type;
    std::uint32_t adler;
    std::uint32_t reserved;
};

static_assert(sizeof(GameStream) == 0x58,
              "Victoria 3 deflate stream size must match the game ABI");

struct NativeAdapter {
    zng_stream stream{};
};

using DeflateInit2Fn = int (*)(void*, int, int, int, int, int, const char*, int);
using DeflateFn = int (*)(void*, int);
using DeflateResetFn = int (*)(void*);
using DeflateEndFn = int (*)(void*);
using InflateInit2Fn = int (*)(void*, int, const char*, int);
using InflateFn = int (*)(void*, int);
using InflateResetFn = int (*)(void*);
using InflateEndFn = int (*)(void*);

vic3::hook::FunctionHookManager g_hooks;
Mode g_mode = Mode::disabled;
int g_canary_level = -1;
bool g_bridge_deflate = true;
bool g_bridge_inflate = true;
std::mutex g_native_streams_mutex;
std::unordered_map<void*, std::shared_ptr<NativeAdapter>> g_native_streams;
thread_local void* g_cached_stream = nullptr;
thread_local std::weak_ptr<NativeAdapter> g_cached_adapter;
DeflateInit2Fn g_original_init2 = nullptr;
DeflateFn g_original_deflate = nullptr;
DeflateResetFn g_original_reset = nullptr;
DeflateEndFn g_original_end = nullptr;
InflateInit2Fn g_original_inflate_init2 = nullptr;
InflateFn g_original_inflate = nullptr;
InflateResetFn g_original_inflate_reset = nullptr;
InflateEndFn g_original_inflate_end = nullptr;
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
std::atomic<std::uint64_t> g_inflate_init_calls{0};
std::atomic<std::uint64_t> g_inflate_calls{0};
std::atomic<std::uint64_t> g_inflate_reset_calls{0};
std::atomic<std::uint64_t> g_inflate_end_calls{0};
std::atomic<std::uint64_t> g_native_inflate_init_calls{0};
std::atomic<std::uint64_t> g_native_inflate_init_failures{0};
std::atomic<std::uint64_t> g_native_inflate_calls{0};
std::atomic<std::uint64_t> g_native_inflate_reset_calls{0};
std::atomic<std::uint64_t> g_native_inflate_end_calls{0};
std::atomic<std::uint64_t> g_inflate_fallbacks{0};
std::atomic<int> g_first_level{INT_MAX};
std::atomic<int> g_first_window_bits{INT_MAX};
std::atomic<int> g_first_strategy{INT_MAX};
#ifdef VIC3_PERF_TESTING
void* g_hook_target_init2 = nullptr;
void* g_hook_target_deflate = nullptr;
void* g_hook_target_reset = nullptr;
void* g_hook_target_end = nullptr;
void* g_hook_target_inflate_init2 = nullptr;
void* g_hook_target_inflate = nullptr;
void* g_hook_target_inflate_reset = nullptr;
void* g_hook_target_inflate_end = nullptr;
#endif

void SyncGameToNative(const GameStream& game, zng_stream& native) {
    native.next_in = game.next_in;
    native.avail_in = game.avail_in;
    native.total_in = game.total_in;
    native.next_out = game.next_out;
    native.avail_out = game.avail_out;
    native.total_out = game.total_out;
    native.data_type = game.data_type;
    native.adler = game.adler;
}

void SyncNativeToGame(const zng_stream& native, GameStream& game) {
    game.next_in = native.next_in;
    game.avail_in = native.avail_in;
    game.total_in = static_cast<std::uint32_t>(native.total_in);
    game.next_out = native.next_out;
    game.avail_out = native.avail_out;
    game.total_out = static_cast<std::uint32_t>(native.total_out);
    game.msg = native.msg;
    game.data_type = native.data_type;
    game.adler = native.adler;
}

void RegisterNativeStream(void* game_stream, std::shared_ptr<NativeAdapter> adapter) {
    g_cached_stream = game_stream;
    g_cached_adapter = adapter;
    std::lock_guard lock(g_native_streams_mutex);
    g_native_streams[game_stream] = std::move(adapter);
}

std::shared_ptr<NativeAdapter> FindNativeStream(void* game_stream) {
    if (game_stream == nullptr) {
        return nullptr;
    }
    if (game_stream == g_cached_stream) {
        if (auto adapter = g_cached_adapter.lock()) {
            return adapter;
        }
    }
    std::lock_guard lock(g_native_streams_mutex);
    const auto iterator = g_native_streams.find(game_stream);
    if (iterator == g_native_streams.end()) {
        return nullptr;
    }
    g_cached_stream = game_stream;
    g_cached_adapter = iterator->second;
    return iterator->second;
}

std::shared_ptr<NativeAdapter> TakeNativeStream(void* game_stream) {
    if (game_stream == nullptr) {
        return nullptr;
    }
    if (game_stream == g_cached_stream) {
        g_cached_stream = nullptr;
        g_cached_adapter.reset();
    }
    std::lock_guard lock(g_native_streams_mutex);
    const auto iterator = g_native_streams.find(game_stream);
    if (iterator == g_native_streams.end()) {
        return nullptr;
    }
    auto adapter = std::move(iterator->second);
    g_native_streams.erase(iterator);
    return adapter;
}

void RecordFallback() {
    g_original_fallbacks.fetch_add(1, std::memory_order_relaxed);
}

void RecordInflateFallback() {
    g_inflate_fallbacks.fetch_add(1, std::memory_order_relaxed);
}

int HookDeflateInit2(void* stream, int level, int method, int window_bits,
                     int mem_level, int strategy, const char* version,
                     int stream_size) {
    if (g_init_calls.fetch_add(1, std::memory_order_relaxed) == 0) {
        g_first_level.store(level, std::memory_order_relaxed);
        g_first_window_bits.store(window_bits, std::memory_order_relaxed);
        g_first_strategy.store(strategy, std::memory_order_relaxed);
    }
    if (g_mode == Mode::canary && g_bridge_deflate && level == g_canary_level &&
        stream != nullptr && version != nullptr &&
        std::strcmp(version, "1.2.11") == 0 &&
        stream_size == 0x58) {
        g_native_init_calls.fetch_add(1, std::memory_order_relaxed);
        auto adapter = std::make_shared<NativeAdapter>();
        const int result = zng_deflateInit2(&adapter->stream, level, method,
                                           window_bits, mem_level, strategy);
        if (result == Z_OK) {
            SyncGameToNative(*static_cast<GameStream*>(stream), adapter->stream);
            RegisterNativeStream(stream, std::move(adapter));
        } else {
            g_native_init_failures.fetch_add(1, std::memory_order_relaxed);
        }
        return result;
    }
    if (g_mode == Mode::canary && g_bridge_deflate) {
        RecordFallback();
    }
    return g_original_init2(stream, level, method, window_bits, mem_level,
                            strategy, version, stream_size);
}

int HookDeflate(void* stream, int flush) {
    g_deflate_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary && g_bridge_deflate) {
        if (const auto adapter = FindNativeStream(stream)) {
            g_native_deflate_calls.fetch_add(1, std::memory_order_relaxed);
            auto& game = *static_cast<GameStream*>(stream);
            auto& native = adapter->stream;
            SyncGameToNative(game, native);
            const int result = zng_deflate(&native, flush);
            SyncNativeToGame(native, game);
            return result;
        }
        RecordFallback();
    }
    return g_original_deflate(stream, flush);
}

int HookDeflateReset(void* stream) {
    g_reset_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary && g_bridge_deflate) {
        if (const auto adapter = FindNativeStream(stream)) {
            g_native_reset_calls.fetch_add(1, std::memory_order_relaxed);
            return zng_deflateReset(&adapter->stream);
        }
        RecordFallback();
    }
    return g_original_reset(stream);
}

int HookDeflateEnd(void* stream) {
    g_end_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary && g_bridge_deflate) {
        if (const auto adapter = TakeNativeStream(stream)) {
            g_native_end_calls.fetch_add(1, std::memory_order_relaxed);
            return zng_deflateEnd(&adapter->stream);
        }
        RecordFallback();
    }
    return g_original_end(stream);
}

int HookInflateInit2(void* stream, int window_bits, const char* version,
                     int stream_size) {
    g_inflate_init_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary && g_bridge_inflate &&
        stream != nullptr && version != nullptr &&
        version[0] == '1' && stream_size == 0x58) {
        g_native_inflate_init_calls.fetch_add(1, std::memory_order_relaxed);
        auto adapter = std::make_shared<NativeAdapter>();
        auto& game = *static_cast<GameStream*>(stream);
        auto& native = adapter->stream;
        native.zalloc = reinterpret_cast<alloc_func>(game.zalloc);
        native.zfree = reinterpret_cast<free_func>(game.zfree);
        native.opaque = game.opaque;
        const int result = zng_inflateInit2(&native, window_bits);
        if (result == Z_OK) {
            SyncGameToNative(game, native);
            RegisterNativeStream(stream, std::move(adapter));
        } else {
            g_native_inflate_init_failures.fetch_add(1, std::memory_order_relaxed);
        }
        return result;
    }
    if (g_mode == Mode::canary && g_bridge_inflate) {
        RecordInflateFallback();
    }
    return g_original_inflate_init2(stream, window_bits, version, stream_size);
}

int HookInflate(void* stream, int flush) {
    g_inflate_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary && g_bridge_inflate) {
        if (const auto adapter = FindNativeStream(stream)) {
            g_native_inflate_calls.fetch_add(1, std::memory_order_relaxed);
            auto& game = *static_cast<GameStream*>(stream);
            auto& native = adapter->stream;
            SyncGameToNative(game, native);
            const int result = zng_inflate(&native, flush);
            SyncNativeToGame(native, game);
            return result;
        }
        RecordInflateFallback();
    }
    return g_original_inflate(stream, flush);
}

int HookInflateReset(void* stream) {
    g_inflate_reset_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary && g_bridge_inflate) {
        if (const auto adapter = FindNativeStream(stream)) {
            g_native_inflate_reset_calls.fetch_add(1, std::memory_order_relaxed);
            return zng_inflateReset(&adapter->stream);
        }
        RecordInflateFallback();
    }
    return g_original_inflate_reset(stream);
}

int HookInflateEnd(void* stream) {
    g_inflate_end_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_mode == Mode::canary && g_bridge_inflate) {
        if (const auto adapter = TakeNativeStream(stream)) {
            g_native_inflate_end_calls.fetch_add(1, std::memory_order_relaxed);
            return zng_inflateEnd(&adapter->stream);
        }
        RecordInflateFallback();
    }
    return g_original_inflate_end(stream);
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

#ifdef VIC3_PERF_TESTING
bool TestCompressionRoundTrip(std::uint8_t* data, std::size_t size,
                              std::uint8_t* compressed, std::size_t capacity,
                              std::size_t* compressed_size) {
    if (data == nullptr || compressed == nullptr || capacity == 0 ||
        compressed_size == nullptr || g_original_init2 == nullptr ||
        g_original_deflate == nullptr || g_original_end == nullptr) {
        return false;
    }
    GameStream stream{};
    if (reinterpret_cast<DeflateInit2Fn>(g_hook_target_init2)(
            &stream, 1, Z_DEFLATED, 15, 8, Z_DEFAULT_STRATEGY,
            "1.2.11", 0x58) != Z_OK) {
        std::fprintf(stderr, "test zlib init failed state=%p size=%d version=%s\n",
                     stream.state, static_cast<int>(sizeof(GameStream)), "1.2.11");
        return false;
    }
    stream.next_in = data;
    stream.avail_in = static_cast<std::uint32_t>(size);
    stream.next_out = compressed;
    stream.avail_out = static_cast<std::uint32_t>(capacity);
    int status = Z_OK;
    while (status == Z_OK) {
        status = reinterpret_cast<DeflateFn>(g_hook_target_deflate)(&stream, Z_FINISH);
    }
    *compressed_size = stream.total_out;
    if (status != Z_STREAM_END) {
        std::fprintf(stderr, "test zlib deflate failed status=%d avail_in=%u avail_out=%u\n",
                     status, stream.avail_in, stream.avail_out);
    }
    reinterpret_cast<DeflateEndFn>(g_hook_target_end)(&stream);
    return status == Z_STREAM_END;
}

bool TestDecompressionRoundTrip(const std::uint8_t* data, std::size_t size,
                                std::vector<std::uint8_t>* decoded) {
    if (data == nullptr || size == 0 || decoded == nullptr ||
        g_original_inflate_init2 == nullptr || g_original_inflate == nullptr ||
        g_original_inflate_end == nullptr) {
        return false;
    }
    GameStream stream{};
    if (reinterpret_cast<InflateInit2Fn>(g_hook_target_inflate_init2)(
            &stream, 15, "1.2.11", 0x58) != Z_OK) {
        std::fprintf(stderr, "test zlib inflate init failed state=%p\n", stream.state);
        return false;
    }
    stream.next_in = data;
    stream.avail_in = static_cast<std::uint32_t>(size);
    decoded->assign(1 << 20, 0);
    stream.next_out = decoded->data();
    stream.avail_out = static_cast<std::uint32_t>(decoded->size());
    int status = Z_OK;
    while (status == Z_OK || status == Z_BUF_ERROR) {
        if (stream.avail_out == 0) {
            const size_t produced = stream.total_out;
            decoded->resize(decoded->size() * 2);
            stream.next_out = decoded->data() + produced;
            stream.avail_out = static_cast<std::uint32_t>(decoded->size() - produced);
        }
        status = reinterpret_cast<InflateFn>(g_hook_target_inflate)(&stream, Z_NO_FLUSH);
        if (stream.avail_in == 0 && status == Z_OK) {
            break;
        }
    }
    decoded->resize(stream.total_out);
    reinterpret_cast<InflateEndFn>(g_hook_target_inflate_end)(&stream);
    return status == Z_STREAM_END;
}

bool TestDeflateResetRoundTrip(std::uint8_t* data, std::size_t size,
                               std::uint8_t* compressed,
                               std::size_t capacity,
                               std::size_t* compressed_size) {
    if (data == nullptr || compressed == nullptr || capacity == 0 ||
        compressed_size == nullptr || g_original_init2 == nullptr ||
        g_original_deflate == nullptr || g_original_end == nullptr) {
        return false;
    }
    GameStream stream{};
    if (reinterpret_cast<DeflateInit2Fn>(g_hook_target_init2)(
            &stream, 1, Z_DEFLATED, 15, 8, Z_DEFAULT_STRATEGY,
            "1.2.11", 0x58) != Z_OK) {
        return false;
    }
    const auto run = [&]() {
        stream.next_in = data;
        stream.avail_in = static_cast<std::uint32_t>(size);
        stream.next_out = compressed;
        stream.avail_out = static_cast<std::uint32_t>(capacity);
        int status = Z_OK;
        while (status == Z_OK) {
            status = reinterpret_cast<DeflateFn>(g_hook_target_deflate)(
                &stream, Z_FINISH);
        }
        *compressed_size = stream.total_out;
        return status == Z_STREAM_END;
    };
    const bool first = run();
    const bool reset = g_hook_target_reset != nullptr &&
        reinterpret_cast<DeflateResetFn>(g_hook_target_reset)(&stream) ==
            Z_OK;
    const bool second = reset && run();
    reinterpret_cast<DeflateEndFn>(g_hook_target_end)(&stream);
    return first && second;
}
#endif

ObserveStatus StartBridge(const void* image, const Config& config) {
    const Mode mode = config.mode;
    const int canary_level = config.canary_level;
    ObserveStatus status{};
    status.mode = mode;
    status.deflate_bridged = config.bridge_deflate;
    status.inflate_bridged = config.bridge_inflate;
    if (mode == Mode::disabled || image == nullptr) {
        return status;
    }

    const auto resolutions = ResolveFunctions(image, true);
    const Resolution* init2 = FindResolution(resolutions, "deflateInit2_");
    const Resolution* deflate = FindResolution(resolutions, "deflate");
    const Resolution* reset = FindResolution(resolutions, "deflateReset");
    const Resolution* end = FindResolution(resolutions, "deflateEnd");
    const Resolution* inflate_init2 = FindResolution(resolutions, "inflateInit2_");
    const Resolution* inflate = FindResolution(resolutions, "inflate");
    const Resolution* inflate_reset = FindResolution(resolutions, "inflateReset");
    const Resolution* inflate_end = FindResolution(resolutions, "inflateEnd");
    if (!HasSingleTarget(init2) || !HasSingleTarget(deflate) ||
        !HasSingleTarget(reset) || !HasSingleTarget(end) ||
        !HasSingleTarget(inflate_init2) || !HasSingleTarget(inflate) ||
        !HasSingleTarget(inflate_reset) || !HasSingleTarget(inflate_end)) {
        return status;
    }
    status.resolved = true;
    if (!config.bridge_deflate && !config.bridge_inflate) {
        return status;
    }
    g_mode = mode;
    g_canary_level = canary_level;
    g_bridge_deflate = config.bridge_deflate;
    g_bridge_inflate = config.bridge_inflate;

    const auto* base = static_cast<const std::uint8_t*>(image);
#ifdef VIC3_PERF_TESTING
    g_hook_target_init2 = const_cast<std::uint8_t*>(base) + init2->rvas.front();
    g_hook_target_deflate = const_cast<std::uint8_t*>(base) + deflate->rvas.front();
    g_hook_target_reset = const_cast<std::uint8_t*>(base) + reset->rvas.front();
    g_hook_target_end = const_cast<std::uint8_t*>(base) + end->rvas.front();
    g_hook_target_inflate_init2 =
        const_cast<std::uint8_t*>(base) + inflate_init2->rvas.front();
    g_hook_target_inflate =
        const_cast<std::uint8_t*>(base) + inflate->rvas.front();
    g_hook_target_inflate_reset =
        const_cast<std::uint8_t*>(base) + inflate_reset->rvas.front();
    g_hook_target_inflate_end =
        const_cast<std::uint8_t*>(base) + inflate_end->rvas.front();
#endif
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
        !g_hooks.Create(
            const_cast<std::uint8_t*>(base) + inflate_init2->rvas.front(),
            reinterpret_cast<void*>(&HookInflateInit2),
            reinterpret_cast<void**>(&g_original_inflate_init2)) ||
        !g_hooks.Create(const_cast<std::uint8_t*>(base) + inflate->rvas.front(),
                        reinterpret_cast<void*>(&HookInflate),
                        reinterpret_cast<void**>(&g_original_inflate)) ||
        !g_hooks.Create(
            const_cast<std::uint8_t*>(base) + inflate_reset->rvas.front(),
            reinterpret_cast<void*>(&HookInflateReset),
            reinterpret_cast<void**>(&g_original_inflate_reset)) ||
        !g_hooks.Create(
            const_cast<std::uint8_t*>(base) + inflate_end->rvas.front(),
            reinterpret_cast<void*>(&HookInflateEnd),
            reinterpret_cast<void**>(&g_original_inflate_end)) ||
        !g_hooks.Enable()) {
        g_hooks.Uninstall();
        g_original_init2 = nullptr;
        g_original_deflate = nullptr;
        g_original_reset = nullptr;
        g_original_end = nullptr;
        g_original_inflate_init2 = nullptr;
        g_original_inflate = nullptr;
        g_original_inflate_reset = nullptr;
        g_original_inflate_end = nullptr;
        g_mode = Mode::disabled;
        return status;
    }

    status.installed = true;
    return status;
}

void StopBridge() {
    g_hooks.Uninstall();
    {
        std::lock_guard lock(g_native_streams_mutex);
        g_native_streams.clear();
    }
    g_original_init2 = nullptr;
    g_original_deflate = nullptr;
    g_original_reset = nullptr;
    g_original_end = nullptr;
    g_original_inflate_init2 = nullptr;
    g_original_inflate = nullptr;
    g_original_inflate_reset = nullptr;
    g_original_inflate_end = nullptr;
    g_mode = Mode::disabled;
    g_canary_level = -1;
    g_bridge_deflate = true;
    g_bridge_inflate = true;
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
        g_inflate_init_calls.load(std::memory_order_relaxed),
        g_inflate_calls.load(std::memory_order_relaxed),
        g_inflate_reset_calls.load(std::memory_order_relaxed),
        g_inflate_end_calls.load(std::memory_order_relaxed),
        g_native_inflate_init_calls.load(std::memory_order_relaxed),
        g_native_inflate_init_failures.load(std::memory_order_relaxed),
        g_native_inflate_calls.load(std::memory_order_relaxed),
        g_native_inflate_reset_calls.load(std::memory_order_relaxed),
        g_native_inflate_end_calls.load(std::memory_order_relaxed),
        g_inflate_fallbacks.load(std::memory_order_relaxed),
    };
}

}  // namespace vic3::zlib

extern "C" void WINAPI Vic3PerfGetCompressionTelemetry(
    vic3::zlib::ObserveSnapshot* snapshot) {
    if (snapshot != nullptr) {
        *snapshot = vic3::zlib::GetObserveSnapshot();
    }
}
