#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <mutex>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

#include "gap_fill.hpp"

namespace spectrapack::solver::detail {

using Cell = std::array<std::int64_t, 3>;
using Shape = std::array<std::uint32_t, 3>;

inline std::uint64_t cell_count(const Shape& shape) noexcept
{
    return std::uint64_t { shape[0] } * shape[1] * shape[2];
}

inline std::size_t at(const Shape& shape, std::uint64_t x, std::uint64_t y, std::uint64_t z) noexcept
{
    return static_cast<std::size_t>(x + shape[0] * (y + std::uint64_t { shape[1] } * z));
}

// A block of cells of the pitch lattice through the origin.
struct Grid {
    Cell first {};
    Shape shape {};
    std::vector<std::uint8_t> cells;
};

// The cells of a posed part: those its surface may reach within `margin` and,
// with another value, those the surface encloses, in a block that leaves a free
// cell around them. Empty when the pose is not a rigid transform.
Grid solid_cells(const geometry::MeshView& mesh, const geometry::Quaternion& rotation,
                 const geometry::Vec3& translation, double pitch, double margin);

// Calls `mark(index)` for every cell of `copy` inside `box`, with its index there.
template <class Mark>
void cells_in_box(const Grid& box, const Grid& copy, const Mark& mark)
{
    Cell from {}, to {};
    for (std::size_t axis = 0; axis != 3; ++axis) {
        from[axis] = std::max<std::int64_t>(0, box.first[axis] - copy.first[axis]);
        to[axis] = std::min<std::int64_t>(copy.shape[axis], box.first[axis] + box.shape[axis] - copy.first[axis]);
    }
    for (auto z = from[2]; z < to[2]; ++z) {
        for (auto y = from[1]; y < to[1]; ++y) {
            for (auto x = from[0]; x < to[0]; ++x) {
                if (copy.cells[at(copy.shape, x, y, z)]) {
                    mark(at(box.shape, copy.first[0] + x - box.first[0], copy.first[1] + y - box.first[1],
                            copy.first[2] + z - box.first[2]));
                }
            }
        }
    }
}

// The part's cells in one rotation, kept as steps through the box grid's array,
// so a translation is free when none of them lands on a blocked cell.
struct RotationCells {
    geometry::Quaternion quaternion {};
    geometry::Vec3 origin {}; // the translation whose cells `steps` holds
    Cell low {};              // cells from there to the first translation inside the box grid
    Shape legal {};           // number of translations inside the box grid per axis
    Shape extent {};          // cells the part spans per axis
    std::vector<std::uint32_t> pattern, steps; // the part's cells in order, and in the order they are tried

    // The translation `cell` steps from the first one inside the box grid.
    [[nodiscard]] geometry::Vec3 translation(const Cell& cell, double pitch) const noexcept
    {
        geometry::Vec3 result {};
        for (std::size_t axis = 0; axis != 3; ++axis) {
            result[axis] = origin[axis] + pitch * static_cast<double>(low[axis] + cell[axis]);
        }
        return result;
    }
    [[nodiscard]] bool free(const std::uint8_t* cells) const noexcept
    {
        for (const auto step : steps) {
            if (cells[step]) {
                return false;
            }
        }
        return true;
    }
};

// The box as cells with only its walls blocked, and the part in each rotation
// that fits it and takes cells no earlier rotation takes.
struct BoxCells {
    double pitch {};
    std::uint64_t working_bytes {};
    Grid blocked;
    std::vector<RotationCells> rotations;
};

// Chooses the pitch and draws both. `grids` is the number of copies of the box
// grid that must fit in memory. Returns why it could not, or nothing.
std::string_view draw_box(const geometry::ValidationContext& context,
                          std::span<const geometry::Quaternion> rotations, const GapFillRequest& request,
                          std::uint32_t grids, const RunControl& control, BoxCells& box);

// Runs `work(worker)` on `threads` threads, this one included, and rethrows the first
// exception any of them met once all have ended. `failed` runs when one is met, to
// tell the others to end early.
template <class Work, class Failed>
void run_threads(std::size_t threads, const Work& work, const Failed& failed)
{
    std::exception_ptr error;
    std::mutex mutex;
    const auto guarded = [&](std::size_t worker) noexcept {
        try {
            work(worker);
        }
        catch (...) {
            const std::lock_guard lock(mutex);
            error = error ? error : std::current_exception();
            failed();
        }
    };
    {
        std::vector<std::jthread> others;
        try {
            for (std::size_t worker = 1; worker < threads; ++worker) {
                others.emplace_back(guarded, worker);
            }
        }
        catch (...) {
            const std::lock_guard lock(mutex);
            error = error ? error : std::current_exception();
            failed();
        }
        guarded(0);
    }
    if (error) {
        std::rethrow_exception(error);
    }
}

// Runs `work(job)` for every job on up to `threads` threads.
template <class Work>
void run_jobs(std::uint32_t threads, std::size_t jobs, const Work& work)
{
    std::atomic<std::size_t> next { 0 };
    run_threads(std::min<std::size_t>(threads, jobs),
                [&](std::size_t) {
        for (auto job = next.fetch_add(1); job < jobs; job = next.fetch_add(1)) {
            work(job);
        }
    },
                [&] { next.store(jobs); });
}

}  // namespace spectrapack::solver::detail
