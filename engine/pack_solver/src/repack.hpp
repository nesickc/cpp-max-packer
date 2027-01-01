#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

#include "compaction.hpp"
#include "gap_fill.hpp"

namespace spectrapack::solver::detail {

struct RepackStats {
    double pitch_mm {};
    std::uint64_t trials {}, moves {}, proposals {}, accepted {}, working_bytes_peak {};
    std::string_view outcome { "REPACK_NOT_RUN" };
};

// Undoes earlier choices: takes a few neighbouring copies out of a box layout,
// fills the hole again in a random order, and keeps the result when it holds at
// least as many copies. All of it happens on the gap filler's conservative cells,
// on every thread; only a layout with more copies than the last accepted one is
// offered to `accept`, and a rejected one is forgotten. `layout` holds the last
// accepted layout on return. Gives up when no copy was gained for a quarter of the
// time there was at the last gain, or in many trials for every copy. `round`
// varies the random choices between calls.
// `stats.working_bytes_peak` is what it holds while `accept` runs.
void repack(const geometry::ValidationContext& context, std::vector<geometry::CopyPose>& layout,
            std::span<const geometry::Quaternion> rotations, const GapFillRequest& request, std::uint64_t round,
            const RunControl& control,
            const std::function<CompactionVerdict(const std::vector<geometry::CopyPose>&)>& accept,
            RepackStats& stats);

}  // namespace spectrapack::solver::detail
