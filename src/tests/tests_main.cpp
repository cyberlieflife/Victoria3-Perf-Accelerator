#include "common/pe_image.h"
#include "common/pattern_scan.h"
#include "common/function_hook.h"

#include <windows.h>

#include <cstdio>
#include <cstdint>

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

}  // namespace

int wmain() {
    TestPatternScanner();
    TestPeInspection();
    TestFunctionHook();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d test(s) failed\n", g_failures);
        return 1;
    }
    std::puts("all tests passed");
    return 0;
}
