#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>

#include "spectrapack/geometry/validation.hpp"
#include "spectrapack/solver/baseline.hpp"

namespace spectrapack::solver::detail {

enum class GapVerdict { accepted, rejected, stop };

// The signed-permutation matrix (row-major, world = M * local) of a cube
// rotation; empty for any other rotation.
std::optional<std::array<int, 9>> cube_matrix(const geometry::Quaternion& quaternion) noexcept;

struct GapFillRequest {
    // The run pitch, and how many times finer than its own rule the grid should be.
    double pitch_mm {};
    double finer { 1 };
    std::uint32_t threads { 1 };
    // The box grid and each rotation's cells must fit, and the scan tries a
    // bounded number of translations; the pitch coarsens until both hold.
    std::uint64_t max_working_bytes {};
    std::uint64_t max_cells { 1ULL << 28 };
    std::uint64_t max_translations { 1ULL << 27 };
    std::uint64_t capacity {};
    // Receives the bytes of the grid and cells of the chosen pitch before they are allocated.
    void (*working_set_estimate)(void*, std::uint64_t) noexcept {};
    void* working_set_context {};
};

struct GapFillStats {
    double pitch_mm {};
    std::uint64_t proposals {}, accepted {}, working_bytes_peak {};
    std::string_view outcome { "GAP_FILL_NOT_RUN" };
};

// Proposes single copies for the gaps of a box layout. The walls and the placed
// copies (their surfaces, conservatively, and what those enclose) are drawn into
// one grid of the box. Each rotation then walks its translations from the bottom
// up and stops at the first where none of its own cells is blocked; the lowest of
// these across rotations is proposed, and an accepted copy is drawn into the grid
// before the walk goes on. The grid is as fine as a thin part needs (see the
// pitch rule in the source), which a test per translation affords where an FFT
// correlation of the whole box would not. Proposals go to `accept`, which must
// validate natively and returns the verdict; cells never authorize a placement.
GapFillStats fill_gaps(const geometry::ValidationContext& context, std::span<const geometry::CopyPose> layout,
                       std::span<const geometry::Quaternion> rotations, const GapFillRequest& request,
                       const RunControl& control,
                       const std::function<GapVerdict(const geometry::CopyPose&)>& accept);

}  // namespace spectrapack::solver::detail
