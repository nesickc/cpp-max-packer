#include "gap_fill.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "box_cells.hpp"
#include "spectrapack/geometry/rigid_transform.hpp"

namespace spectrapack::solver::detail {
namespace {

// One rotation's scan of the box.
struct Scan {
    const RotationCells* part {};
    std::uint64_t cursor {}; // next translation to try: X fastest, Z slowest
    bool settled {};         // the cursor's translation was free at the last look
};

}  // namespace

std::optional<std::array<int, 9>> cube_matrix(const geometry::Quaternion& quaternion) noexcept
{
    const auto transform = geometry::RigidTransform::make(quaternion, {});
    if (!transform) {
        return {};
    }
    std::array<int, 9> matrix {};
    for (int column = 0; column != 3; ++column) {
        geometry::Vec3 basis {};
        basis[column] = 1;
        const auto image = transform->apply(basis);
        int nonzero = 0;
        for (int row = 0; row != 3; ++row) {
            const auto value = std::lround(image[row]);
            if (std::abs(image[row] - static_cast<double>(value)) > 1e-9) {
                return {};
            }
            matrix[row * 3 + column] = static_cast<int>(value);
            nonzero += value != 0;
        }
        if (nonzero != 1) {
            return {};
        }
    }
    return matrix;
}

GapFillStats fill_gaps(const geometry::ValidationContext& context, std::span<const geometry::CopyPose> layout,
                       std::span<const geometry::Quaternion> rotations, const GapFillRequest& request,
                       const RunControl& control,
                       const std::function<GapVerdict(const geometry::CopyPose&)>& accept)
{
    GapFillStats stats;
    if (request.capacity <= layout.size()) {
        stats.outcome = "GAP_FILL_UNAVAILABLE";
        return stats;
    }
    BoxCells box;
    if (const auto failure = draw_box(context, rotations, request, 1, control, box); !failure.empty()) {
        stats.outcome = failure;
        return stats;
    }
    const auto mesh = context.object()->mesh();
    const double pair = context.constraints().pair_clearance_mm, pitch = box.pitch;
    const std::uint32_t threads = std::max<std::uint32_t>(1, request.threads);
    stats.pitch_mm = pitch;
    stats.working_bytes_peak = box.working_bytes;
    auto& blocked = box.blocked;
    const auto block = [&](const Grid& copy) {
        cells_in_box(blocked, copy, [&](std::size_t index) { blocked.cells[index] = 1; });
    };
    std::unordered_set<std::string> ids;
    for (std::size_t begin = 0; begin != layout.size();) {
        if (control.poll() != runtime::StopCause::none) {
            stats.outcome = "GAP_FILL_INTERRUPTED";
            return stats;
        }
        const auto count = std::min<std::size_t>(threads, layout.size() - begin);
        std::vector<Grid> drawn(count);
        run_jobs(threads, count, [&](std::size_t job) {
            const auto& pose = layout[begin + job];
            drawn[job] = solid_cells(mesh, pose.rotation_xyzw, pose.translation_mm, pitch, pair);
        });
        for (std::size_t job = 0; job != count; ++job) {
            if (drawn[job].cells.empty()) {
                stats.outcome = "GAP_FILL_FIELD";
                return stats;
            }
            block(drawn[job]);
            ids.insert(layout[begin + job].copy_id);
        }
        begin += count;
    }

    std::vector<Scan> states;
    for (const auto& rotation : box.rotations) {
        states.push_back({ &rotation });
    }

    // Moves a rotation's cursor to its next free translation, in rows along X.
    std::atomic<bool> interrupted { false };
    const auto advance = [&](Scan& state) {
        const std::uint64_t row = state.part->legal[0], rows = state.part->legal[1], layers = state.part->legal[2];
        auto x = state.cursor % row, y = state.cursor / row % rows, z = state.cursor / (row * rows);
        for (; z != layers; ++z, y = 0) {
            for (; y != rows; ++y, x = 0) {
                if (interrupted.load(std::memory_order_relaxed) || control.poll() != runtime::StopCause::none) {
                    interrupted.store(true);
                    state.cursor = x + row * (y + rows * z);
                    return;
                }
                const auto* cells = blocked.cells.data() + at(blocked.shape, 0, y, z);
                for (; x != row; ++x) {
                    if (state.part->free(cells + x)) {
                        state.cursor = x + row * (y + rows * z);
                        state.settled = true;
                        return;
                    }
                }
            }
        }
        state.cursor = row * rows * layers;
    };

    std::uint64_t serial = layout.size();
    for (auto copies = layout.size(); copies < request.capacity;) {
        std::vector<Scan*> pending;
        for (auto& state : states) {
            if (!state.settled && state.cursor < cell_count(state.part->legal)) {
                pending.push_back(&state);
            }
        }
        run_jobs(threads, pending.size(), [&](std::size_t job) { advance(*pending[job]); });
        if (interrupted.load() || control.poll() != runtime::StopCause::none) {
            stats.outcome = "GAP_FILL_INTERRUPTED";
            return stats;
        }
        // Lowest free translation first, by the part's bottom cell along Z,
        // then Y, then X: the order every cursor walks in.
        Scan* best = nullptr;
        std::array<std::uint64_t, 3> best_cell {};
        for (auto& state : states) {
            if (!state.settled) {
                continue;
            }
            const std::uint64_t row = state.part->legal[0], rows = state.part->legal[1];
            const std::array<std::uint64_t, 3> cell { state.cursor / (row * rows), state.cursor / row % rows,
                                                      state.cursor % row };
            if (!best || cell < best_cell) {
                best = &state;
                best_cell = cell;
            }
        }
        if (!best) {
            stats.outcome = "GAP_FILL_EXHAUSTED";
            return stats;
        }
        geometry::CopyPose pose;
        do {
            pose.copy_id = "gap-" + std::to_string(serial++);
        } while (ids.contains(pose.copy_id));
        pose.translation_mm = best->part->translation({ static_cast<std::int64_t>(best_cell[2]),
                                                        static_cast<std::int64_t>(best_cell[1]),
                                                        static_cast<std::int64_t>(best_cell[0]) }, pitch);
        pose.rotation_xyzw = best->part->quaternion;
        ++stats.proposals;
        const auto verdict = accept(pose);
        if (verdict == GapVerdict::stop) {
            stats.outcome = "GAP_FILL_STOPPED";
            return stats;
        }
        ++best->cursor;
        best->settled = false;
        if (verdict == GapVerdict::rejected) {
            continue;
        }
        ++stats.accepted;
        ++copies;
        ids.insert(pose.copy_id);
        // The new copy blocks cells; every rotation looks at its translation again.
        block(solid_cells(mesh, pose.rotation_xyzw, pose.translation_mm, pitch, pair));
        for (auto& state : states) {
            state.settled = false;
        }
    }
    stats.outcome = "GAP_FILL_CAPACITY";
    return stats;
}

}  // namespace spectrapack::solver::detail
