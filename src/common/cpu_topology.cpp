#include "common/cpu_topology.h"

#ifdef max
#undef max
#endif

#include <algorithm>
#include <memory>
#include <new>

namespace vic3::cpu {

bool Topology::empty() const {
    return cores.empty();
}

std::uint32_t Topology::primary_performance_processor() const {
    return performance_processors.empty() ? 0 : performance_processors.front();
}

Topology Inspect() {
    Topology topology{};
    DWORD bytes = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes == 0) {
        return topology;
    }

    std::unique_ptr<std::uint8_t[]> buffer(new (std::nothrow) std::uint8_t[bytes]);
    if (buffer == nullptr ||
        !GetLogicalProcessorInformationEx(
            RelationProcessorCore,
            reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.get()),
            &bytes)) {
        return topology;
    }

    const std::uint8_t* cursor = buffer.get();
    const std::uint8_t* end = cursor + bytes;
    while (cursor < end) {
        const auto* relation =
            reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(cursor);
        if (relation->Relationship == RelationProcessorCore) {
            const PROCESSOR_RELATIONSHIP& core = relation->Processor;
            topology.max_efficiency_class =
                std::max(topology.max_efficiency_class, core.EfficiencyClass);
            Core inspected{0, core.EfficiencyClass, CoreKind::unknown, {}};
            for (WORD group = 0; group < core.GroupCount; ++group) {
                const KAFFINITY mask = core.GroupMask[group].Mask;
                for (std::uint32_t bit = 0; bit < 64; ++bit) {
                    if ((mask & (static_cast<KAFFINITY>(1) << bit)) == 0) {
                        continue;
                    }
                    const std::uint32_t processor =
                        (static_cast<std::uint32_t>(core.GroupMask[group].Group) << 6) | bit;
                    if (inspected.processor == 0) {
                        inspected.processor = processor;
                    }
                    inspected.logical_processors.push_back(processor);
                }
            }
            if (!inspected.logical_processors.empty()) {
                topology.cores.push_back(std::move(inspected));
            }
        }
        if (relation->Size == 0) {
            break;
        }
        cursor += relation->Size;
    }

    ClassifyCores(topology);
    return topology;
}

void ClassifyCores(Topology& topology) {
    topology.performance_processors.clear();
    topology.efficiency_processors.clear();
    for (Core& core : topology.cores) {
        // Windows assigns higher classes to faster cores on hybrid CPUs.
        core.kind = core.efficiency_class == topology.max_efficiency_class
            ? CoreKind::performance
            : CoreKind::efficiency;
        if (core.kind == CoreKind::performance) {
            topology.performance_processors.insert(
                topology.performance_processors.end(),
                core.logical_processors.begin(), core.logical_processors.end());
        } else {
            topology.efficiency_processors.insert(
                topology.efficiency_processors.end(),
                core.logical_processors.begin(), core.logical_processors.end());
        }
    }
}

std::uint32_t ProcessorCount(const Topology& topology, CoreKind kind) {
    return static_cast<std::uint32_t>(std::count_if(
        topology.cores.begin(), topology.cores.end(),
        [kind](const Core& core) { return core.kind == kind; }));
}

std::vector<std::uint32_t> SpreadLogicalProcessors(
    const Topology& topology, CoreKind kind) {
    std::vector<std::uint32_t> lanes;
    std::size_t width = 0;
    for (const Core& core : topology.cores) {
        if (core.kind != kind) {
            continue;
        }
        width = std::max(width, core.logical_processors.size());
    }
    const auto count = static_cast<std::size_t>(ProcessorCount(topology, kind));
    lanes.reserve(width * count);
    // Fill every physical core before assigning sibling SMT lanes.
    for (std::size_t lane = 0; lane < width; ++lane) {
        for (const Core& core : topology.cores) {
            if (core.kind == kind && lane < core.logical_processors.size()) {
                lanes.push_back(core.logical_processors[lane]);
            }
        }
    }
    return lanes;
}

}  // namespace vic3::cpu
