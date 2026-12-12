#pragma once

#include <windows.h>

#include <cstdint>
#include <vector>

namespace vic3::cpu {

enum class CoreKind : std::uint8_t {
    unknown = 0,
    efficiency = 1,
    performance = 2,
};

struct Core {
    std::uint32_t processor = 0;
    std::uint8_t efficiency_class = 0;
    CoreKind kind = CoreKind::unknown;
    std::vector<std::uint32_t> logical_processors;
};

struct Topology {
    std::vector<Core> cores;
    std::vector<std::uint32_t> performance_processors;
    std::vector<std::uint32_t> efficiency_processors;
    std::uint8_t max_efficiency_class = 0;

    bool empty() const;
    std::uint32_t primary_performance_processor() const;
};

Topology Inspect();

void ClassifyCores(Topology& topology);

std::uint32_t ProcessorCount(const Topology& topology, CoreKind kind);

std::vector<std::uint32_t> SpreadLogicalProcessors(
    const Topology& topology, CoreKind kind);

}  // namespace vic3::cpu
