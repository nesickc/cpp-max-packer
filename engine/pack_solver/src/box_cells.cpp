#include "box_cells.hpp"

#include <cmath>
#include <limits>
#include <tuple>
#include <utility>
#include <variant>

#include "spectrapack/geometry/rigid_transform.hpp"

namespace spectrapack::solver::detail {
namespace {

using geometry::Vec3;
constexpr double infinity = std::numeric_limits<double>::infinity();

// A cell's box is grown by the margin and by a millionth of a cell, so rounding
// can only add cells: a cell that a surface may reach counts as reached.
double reach(double pitch, double margin) noexcept
{
    return pitch * (0.5 + 1e-6) + margin;
}

// The cells whose grown boxes meet the span [low, high] along one axis.
std::pair<std::int64_t, std::int64_t> cell_span(double low, double high, double pitch, double half) noexcept
{
    return { static_cast<std::int64_t>(std::ceil((low - half) / pitch - 0.5)),
             static_cast<std::int64_t>(std::floor((high + half) / pitch - 0.5)) };
}

// Calls `mark(cell)` for every lattice cell whose box, grown by `margin` on every
// side, meets the triangle (separating axes: the triangle's plane and its three
// axis projections).
template <class Mark>
void raster_triangle(const std::array<Vec3, 3>& points, double pitch, double margin, const Mark& mark)
{
    const double half = reach(pitch, margin);
    Cell first {}, last {};
    for (std::size_t axis = 0; axis != 3; ++axis) {
        const auto [low, high] = std::minmax({ points[0][axis], points[1][axis], points[2][axis] });
        std::tie(first[axis], last[axis]) = cell_span(low, high, pitch, half);
    }
    const Vec3 u { points[1][0] - points[0][0], points[1][1] - points[0][1], points[1][2] - points[0][2] };
    const Vec3 v { points[2][0] - points[0][0], points[2][1] - points[0][1], points[2][2] - points[0][2] };
    const Vec3 normal { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
    const double slab = half * (std::abs(normal[0]) + std::abs(normal[1]) + std::abs(normal[2]));
    const auto centre = [&](std::int64_t index) { return (static_cast<double>(index) + 0.5) * pitch; };
    // Whether the cell's square meets the triangle seen along `axis`.
    const auto meets = [&](std::size_t axis, const Vec3& cell) {
        const std::size_t a = (axis + 1) % 3, b = (axis + 2) % 3;
        const double turn = normal[axis] < 0 ? -1 : 1;
        for (std::size_t corner = 0; corner != 3; ++corner) {
            const auto& from = points[corner];
            const auto& to = points[(corner + 1) % 3];
            const double inward_a = -turn * (to[b] - from[b]), inward_b = turn * (to[a] - from[a]);
            if (inward_a * (cell[a] - from[a]) + inward_b * (cell[b] - from[b]) +
                    half * (std::abs(inward_a) + std::abs(inward_b)) < 0) {
                return false;
            }
        }
        return true;
    };
    // Walk the cells seen along the normal's largest axis; the plane then leaves
    // a short run of cells along it.
    const std::size_t along = std::abs(normal[0]) >= std::abs(normal[1]) && std::abs(normal[0]) >= std::abs(normal[2])
                                  ? 0
                                  : std::abs(normal[1]) >= std::abs(normal[2]) ? 1 : 2;
    const std::size_t a = (along + 1) % 3, b = (along + 2) % 3;
    Cell index {};
    Vec3 cell {};
    for (index[b] = first[b]; index[b] <= last[b]; ++index[b]) {
        cell[b] = centre(index[b]);
        for (index[a] = first[a]; index[a] <= last[a]; ++index[a]) {
            cell[a] = centre(index[a]);
            auto from = first[along], to = last[along];
            if (normal[along] != 0) {
                if (!meets(along, cell)) {
                    continue;
                }
                const double middle = points[0][along] - (normal[a] * (cell[a] - points[0][a]) +
                                                          normal[b] * (cell[b] - points[0][b])) / normal[along];
                const auto run = cell_span(middle, middle, pitch, slab / std::abs(normal[along]));
                from = std::max(from, run.first);
                to = std::min(to, run.second);
            }
            for (index[along] = from; index[along] <= to; ++index[along]) {
                cell[along] = centre(index[along]);
                if (meets(a, cell) && meets(b, cell)) {
                    mark(index);
                }
            }
        }
    }
}

constexpr std::uint8_t kSurface = 1, kInside = 2;

// Twice the solid's volume over its surface area: the thickness of a plate, a
// third of a cube's side. Zero when the mesh has no area.
double thickness(const geometry::MeshView& mesh) noexcept
{
    double volume {}, area {};
    for (const auto& triangle : mesh.triangles) {
        const auto& a = mesh.vertices[triangle[0]];
        const auto& b = mesh.vertices[triangle[1]];
        const auto& c = mesh.vertices[triangle[2]];
        const Vec3 u { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, v { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
        const Vec3 normal { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
        area += std::hypot(normal[0], normal[1], normal[2]) / 2;
        volume += (a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
                   a[2] * (b[0] * c[1] - b[1] * c[0])) / 6;
    }
    return area > 0 ? 2 * std::abs(volume) / area : 0;
}

}  // namespace

Grid solid_cells(const geometry::MeshView& mesh, const geometry::Quaternion& rotation,
                 const geometry::Vec3& translation, double pitch, double margin)
{
    Grid grid;
    const auto pose = geometry::RigidTransform::make(rotation, translation);
    if (!pose || mesh.vertices.empty()) {
        return grid;
    }
    std::vector<Vec3> points;
    points.reserve(mesh.vertices.size());
    Vec3 low { infinity, infinity, infinity }, high { -infinity, -infinity, -infinity };
    for (const auto& vertex : mesh.vertices) {
        points.push_back(pose->apply(vertex));
        for (std::size_t axis = 0; axis != 3; ++axis) {
            low[axis] = std::min(low[axis], points.back()[axis]);
            high[axis] = std::max(high[axis], points.back()[axis]);
        }
    }
    for (std::size_t axis = 0; axis != 3; ++axis) {
        const auto span = cell_span(low[axis], high[axis], pitch, reach(pitch, margin));
        grid.first[axis] = span.first - 1;
        grid.shape[axis] = static_cast<std::uint32_t>(span.second - span.first + 3);
    }
    grid.cells.assign(cell_count(grid.shape), 0);
    for (const auto& triangle : mesh.triangles) {
        raster_triangle({ points[triangle[0]], points[triangle[1]], points[triangle[2]] }, pitch, margin,
                        [&](const Cell& cell) {
            grid.cells[at(grid.shape, cell[0] - grid.first[0], cell[1] - grid.first[1], cell[2] - grid.first[2])] =
                kSurface;
        });
    }
    // Flood the outside from a corner of the free rim; what the flood does not
    // reach lies inside the surface.
    constexpr std::uint8_t outside = 3;
    std::vector<std::array<std::uint32_t, 3>> open { { 0, 0, 0 } };
    grid.cells[0] = outside;
    while (!open.empty()) {
        const auto cell = open.back();
        open.pop_back();
        for (std::size_t axis = 0; axis != 3; ++axis) {
            for (const int step : { -1, 1 }) {
                auto next = cell;
                if (step < 0 ? next[axis] == 0 : next[axis] + 1 == grid.shape[axis]) {
                    continue;
                }
                next[axis] += step;
                auto& value = grid.cells[at(grid.shape, next[0], next[1], next[2])];
                if (!value) {
                    value = outside;
                    open.push_back(next);
                }
            }
        }
    }
    for (auto& value : grid.cells) {
        value = value == outside ? 0 : value == kSurface ? kSurface : kInside;
    }
    return grid;
}

std::string_view draw_box(const geometry::ValidationContext& context,
                          std::span<const geometry::Quaternion> rotations, const GapFillRequest& request,
                          std::uint32_t grids, const RunControl& control, BoxCells& box)
{
    const auto* walls = std::get_if<geometry::BoxDimensions>(&context.container());
    const auto mesh = context.object()->mesh();
    if (!walls || rotations.empty() || !(request.pitch_mm > 0) || mesh.triangles.empty()) {
        return "GAP_FILL_UNAVAILABLE";
    }
    const auto bounds = context.object()->bounds_mm();
    const Vec3 size { bounds.max[0] - bounds.min[0], bounds.max[1] - bounds.min[1], bounds.max[2] - bounds.min[2] };
    const double smallest = std::min({ size[0], size[1], size[2] });
    const double pair = context.constraints().pair_clearance_mm, wall = context.constraints().wall_clearance_mm;
    const std::array<double, 3> room { walls->width_mm, walls->depth_mm, walls->height_mm };
    const std::uint32_t threads = std::max<std::uint32_t>(1, request.threads);

    // About 40^3 cells across the part's bounds resolve the gaps of a compact part,
    // and the run pitch is used when it is coarser than that. A thin part needs
    // more: conservative cells thicken a plate by up to a cell on each side, so it
    // gets four cells through its thickness. A caller with time left asks for a
    // finer grid still. The pitch then coarsens until the grids fit in memory and
    // the scan has a bounded number of translations to try.
    const double wanted =
        std::max(request.pitch_mm, std::min(smallest / 3, std::cbrt(size[0] * size[1] * size[2] / 65536)));
    const double thin = thickness(mesh) / 4;
    auto& blocked = box.blocked;
    double pitch = (thin > 0 ? std::min(wanted, thin) : wanted) / std::max(1.0, request.finer);
    for (;; pitch *= 1.25) {
        if (!(pitch <= smallest / 3)) {
            return "GAP_FILL_RESOLUTION";
        }
        // The box with a one-cell rim. A rotation tries the translations that
        // keep its turned bounds in the box and holds its cells twice; every
        // thread holds one part's block of cells while the layout is drawn.
        double cells = 1, translations {}, part {};
        for (std::size_t axis = 0; axis != 3; ++axis) {
            blocked.first[axis] = -1;
            blocked.shape[axis] = static_cast<std::uint32_t>(std::min(std::ceil(room[axis] / pitch), 1e6)) + 2;
            cells *= blocked.shape[axis];
        }
        double working = cells * grids;
        for (const auto& quaternion : rotations) {
            const auto transform = geometry::RigidTransform::make(quaternion, {});
            if (!transform) {
                return "GAP_FILL_FIELD";
            }
            Vec3 low { infinity, infinity, infinity }, high { -infinity, -infinity, -infinity };
            for (unsigned corner = 0; corner != 8; ++corner) {
                const auto turned = transform->apply({ corner & 1 ? bounds.max[0] : bounds.min[0],
                                                       corner & 2 ? bounds.max[1] : bounds.min[1],
                                                       corner & 4 ? bounds.max[2] : bounds.min[2] });
                for (std::size_t axis = 0; axis != 3; ++axis) {
                    low[axis] = std::min(low[axis], turned[axis]);
                    high[axis] = std::max(high[axis], turned[axis]);
                }
            }
            double legal = 1, block = 1;
            for (std::size_t axis = 0; axis != 3; ++axis) {
                const double extent = std::ceil((high[axis] - low[axis] + 2 * pair) / pitch) + 4;
                legal *= std::max(0.0, blocked.shape[axis] - extent + 1);
                block *= extent;
            }
            translations += legal;
            working += legal > 0 ? block * 2 * sizeof(std::uint32_t) : 0;
            part = std::max(part, block);
        }
        working += part * threads;
        if (cells <= static_cast<double>(request.max_cells) &&
            translations <= static_cast<double>(request.max_translations) &&
            working <= static_cast<double>(request.max_working_bytes)) {
            box.pitch = pitch;
            box.working_bytes = static_cast<std::uint64_t>(working);
            if (request.working_set_estimate) {
                request.working_set_estimate(request.working_set_context, box.working_bytes);
            }
            break;
        }
    }

    // Only the walls block cells here; the caller adds the placed copies, grown by
    // the pair clearance.
    blocked.cells.assign(cell_count(blocked.shape), 0);
    for (std::uint32_t z = 0; z != blocked.shape[2]; ++z) {
        for (std::uint32_t y = 0; y != blocked.shape[1]; ++y) {
            for (std::uint32_t x = 0; x != blocked.shape[0]; ++x) {
                const std::array<std::uint32_t, 3> local { x, y, z };
                bool open = true;
                for (std::size_t axis = 0; axis != 3 && open; ++axis) {
                    const double low = static_cast<double>(blocked.first[axis] + local[axis]) * pitch;
                    open = low >= wall && low + pitch <= room[axis] - wall;
                }
                blocked.cells[at(blocked.shape, x, y, z)] = !open;
            }
        }
    }

    auto& states = box.rotations;
    states.clear();
    states.reserve(rotations.size());
    for (const auto& quaternion : rotations) {
        if (control.poll() != runtime::StopCause::none) {
            return "GAP_FILL_INTERRUPTED";
        }
        // The turned part is drawn with its low corner just inside a cell, so
        // that it takes the fewest cells and can sit against a wall.
        RotationCells state;
        state.quaternion = quaternion;
        const auto transform = geometry::RigidTransform::make(quaternion, {});
        if (!transform) {
            return "GAP_FILL_FIELD";
        }
        Vec3 low { infinity, infinity, infinity };
        for (const auto& vertex : mesh.vertices) {
            const auto point = transform->apply(vertex);
            for (std::size_t axis = 0; axis != 3; ++axis) {
                low[axis] = std::min(low[axis], point[axis]);
            }
        }
        for (std::size_t axis = 0; axis != 3; ++axis) {
            state.origin[axis] = 1e-4 * pitch - low[axis];
        }
        const auto part = solid_cells(mesh, quaternion, state.origin, pitch, 0);
        Cell first { std::numeric_limits<std::int64_t>::max(), std::numeric_limits<std::int64_t>::max(),
                     std::numeric_limits<std::int64_t>::max() };
        Cell last { std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::min(),
                    std::numeric_limits<std::int64_t>::min() };
        for (std::uint32_t z = 0; z != part.shape[2]; ++z) {
            for (std::uint32_t y = 0; y != part.shape[1]; ++y) {
                for (std::uint32_t x = 0; x != part.shape[0]; ++x) {
                    if (part.cells[at(part.shape, x, y, z)]) {
                        const Cell cell { x, y, z };
                        for (std::size_t axis = 0; axis != 3; ++axis) {
                            first[axis] = std::min(first[axis], cell[axis]);
                            last[axis] = std::max(last[axis], cell[axis]);
                        }
                    }
                }
            }
        }
        bool fits = first[0] <= last[0];
        for (std::size_t axis = 0; axis != 3 && fits; ++axis) {
            const auto extent = last[axis] - first[axis] + 1;
            state.low[axis] = blocked.first[axis] - (part.first[axis] + first[axis]);
            fits = extent <= std::int64_t { blocked.shape[axis] };
            state.extent[axis] = static_cast<std::uint32_t>(extent);
            state.legal[axis] = fits ? static_cast<std::uint32_t>(blocked.shape[axis] - extent + 1) : 0;
        }
        if (!fits) {
            continue;
        }
        // Surface cells first: a blocked translation is usually blocked there.
        std::vector<std::uint32_t> inner;
        for (std::int64_t z = first[2]; z <= last[2]; ++z) {
            for (std::int64_t y = first[1]; y <= last[1]; ++y) {
                for (std::int64_t x = first[0]; x <= last[0]; ++x) {
                    const auto kind = part.cells[at(part.shape, x, y, z)];
                    if (kind) {
                        const auto step =
                            static_cast<std::uint32_t>(at(blocked.shape, x - first[0], y - first[1], z - first[2]));
                        state.pattern.push_back(step);
                        (kind == kSurface ? state.steps : inner).push_back(step);
                    }
                }
            }
        }
        // A symmetric part gives the same cells in several rotations; one scan serves them.
        if (std::any_of(states.begin(), states.end(),
                        [&](const RotationCells& other) { return other.pattern == state.pattern; })) {
            continue;
        }
        // In a fixed scattered order, so that one of the blocked cells is found soon.
        std::uint64_t random = 88172645463325252ULL;
        for (auto* cells : { &state.steps, &inner }) {
            for (std::size_t index = cells->size(); index > 1; --index) {
                random ^= random << 13;
                random ^= random >> 7;
                random ^= random << 17;
                std::swap((*cells)[index - 1], (*cells)[random % index]);
            }
        }
        state.steps.insert(state.steps.end(), inner.begin(), inner.end());
        states.push_back(std::move(state));
    }
    return {};
}

}  // namespace spectrapack::solver::detail
