#pragma once

#include <cstdint>

namespace vic3::compute {

enum class Task : std::uint32_t {
    recalculate_modifier_nodes = 1,
    update_pop_growth = 2,
    update_employment = 3,
    process_economic_migration = 4,
    update_world_market = 5,
    prepare_navy_ai_data = 6,
    update_ai = 7,
};

struct Config {
    bool enabled = false;
};

struct Status {
    bool supported_build = false;
    bool initialized = false;
    std::uint32_t installed_hooks = 0;
};

struct TaskSnapshot {
    std::uint64_t calls = 0;
    std::uint64_t total_ns = 0;
    std::uint64_t max_ns = 0;
};

const char* TaskName(Task task);

Status Initialize(const Config& config);

Status GetStatus();

TaskSnapshot GetTaskSnapshot(Task task);

std::uint64_t GetTotalCalls();

std::uint64_t GetTotalNanoseconds();

void Shutdown();

bool WriteSnapshot(const wchar_t* path);

void TestRecordTiming(std::uint32_t task_id, std::uint64_t begin,
                      std::uint64_t end, std::uint64_t frequency);

TaskSnapshot TestGetTimingSnapshot(std::uint32_t task_id);

void TestResetTimingRecorder();

bool TestInstallHooks(void* const* targets);

void TestSetTimingEnabled(bool enabled);

}  // namespace vic3::compute
