#include "gap_fill.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <variant>
#include <vector>

#include "spectrapack/geometry/rigid_transform.hpp"

namespace spectrapack::solver::detail {
namespace {

using geometry::Vec3;
using Cell = std::array<std::int64_t, 3>;
using Shape = std::array<std::uint32_t, 3>;
constexpr double infinity = std::numeric_limits<double>::infinity();

std::uint64_t cell_count(const Shape& shape) noexcept
{
    return std::uint64_t { shape[0] } * shape[1] * shape[2];
}

std::size_t at(const Shape& shape, std::uint64_t x, std::uint64_t y, std::uint64_t z) noexcept
{
    return static_cast<std::size_t>(x + shape[0] * (y + std::uint64_t { shape[1] } * z));
}

// A block of cells of the pitch lattice through the origin.
struct Grid {
    Cell first {};
    Shape shape {};
    std::vector<std::uint8_t> cells;
};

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

// The cells of a posed part: those its surface may reach within `margin`
// (kSurface) and those the surface encloses (kInside), in a block that leaves a
// free cell around them. Empty when the pose is not a rigid transform.
Grid solid_cells(const geometry::MeshView& mesh, const geometry::Quaternion& rotation, const Vec3& translation,
                 double pitch, double margin)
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

// One rotation's scan of the box. The part's cells are kept as steps through
// the box grid's array, so a translation is free when none of them lands on a
// blocked cell.
struct Rotation {
    geometry::Quaternion quaternion {};
    Vec3 origin {}; // the translation whose cells `steps` holds
    Cell low {};    // cells from there to the first translation inside the box grid
    Shape legal {}; // number of translations inside the box grid per axis
    std::vector<std::uint32_t> pattern, steps; // the part's cells in order, and in the order they are tried
    std::uint64_t cursor {}; // next translation to try: X fastest, Z slowest
    bool settled {};         // the cursor's translation was free at the last look
};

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

// Runs `work(job)` for every job on up to `threads` threads.
template <class Work>
void run_jobs(std::uint32_t threads, std::size_t jobs, const Work& work)
{
    std::atomic<std::size_t> next { 0 };
    const auto loop = [&] {
        for (auto job = next.fetch_add(1); job < jobs; job = next.fetch_add(1)) {
            work(job);
        }
    };
    std::vector<std::thread> others;
    for (std::size_t worker = 1; worker < std::min<std::size_t>(threads, jobs); ++worker) {
        others.emplace_back(loop);
    }
    loop();
    for (auto& other : others) {
        other.join();
    }
}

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
    const auto* box = std::get_if<geometry::BoxDimensions>(&context.container());
    const auto mesh = context.object()->mesh();
    if (!box || rotations.empty() || !(request.pitch_mm > 0) || request.capacity <= layout.size() ||
        mesh.triangles.empty()) {
        stats.outcome = "GAP_FILL_UNAVAILABLE";
        return stats;
    }
    const auto bounds = context.object()->bounds_mm();
    const Vec3 size { bounds.max[0] - bounds.min[0], bounds.max[1] - bounds.min[1], bounds.max[2] - bounds.min[2] };
    const double smallest = std::min({ size[0], size[1], size[2] });
    const double pair = context.constraints().pair_clearance_mm, wall = context.constraints().wall_clearance_mm;
    const std::array<double, 3> room { box->width_mm, box->depth_mm, box->height_mm };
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
    Grid blocked;
    double pitch = (thin > 0 ? std::min(wanted, thin) : wanted) / std::max(1.0, request.finer);
    for (;; pitch *= 1.25) {
        if (!(pitch <= smallest / 3)) {
            stats.outcome = "GAP_FILL_RESOLUTION";
            return stats;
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
        double working = cells;
        for (const auto& quaternion : rotations) {
            const auto transform = geometry::RigidTransform::make(quaternion, {});
            if (!transform) {
                stats.outcome = "GAP_FILL_FIELD";
                return stats;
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
            stats.pitch_mm = pitch;
            stats.working_bytes_peak = static_cast<std::uint64_t>(working);
            if (request.working_set_estimate) {
                request.working_set_estimate(request.working_set_context, stats.working_bytes_peak);
            }
            break;
        }
    }

    // Blocked cells: those not wholly inside the walls' clearance, and those of
    // the placed copies grown by the pair clearance.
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
    const auto block = [&](const Grid& copy) {
        std::array<std::int64_t, 3> from {}, to {};
        for (std::size_t axis = 0; axis != 3; ++axis) {
            from[axis] = std::max<std::int64_t>(0, blocked.first[axis] - copy.first[axis]);
            to[axis] = std::min<std::int64_t>(copy.shape[axis],
                                              blocked.first[axis] + blocked.shape[axis] - copy.first[axis]);
        }
        for (auto z = from[2]; z < to[2]; ++z) {
            for (auto y = from[1]; y < to[1]; ++y) {
                for (auto x = from[0]; x < to[0]; ++x) {
                    if (copy.cells[at(copy.shape, x, y, z)]) {
                        blocked.cells[at(blocked.shape, copy.first[0] + x - blocked.first[0],
                                         copy.first[1] + y - blocked.first[1], copy.first[2] + z - blocked.first[2])] = 1;
                    }
                }
            }
        }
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

    std::vector<Rotation> states;
    states.reserve(rotations.size());
    for (const auto& quaternion : rotations) {
        if (control.poll() != runtime::StopCause::none) {
            stats.outcome = "GAP_FILL_INTERRUPTED";
            return stats;
        }
        // The turned part is drawn with its low corner just inside a cell, so
        // that it takes the fewest cells and can sit against a wall.
        Rotation state;
        state.quaternion = quaternion;
        const auto transform = geometry::RigidTransform::make(quaternion, {});
        if (!transform) {
            stats.outcome = "GAP_FILL_FIELD";
            return stats;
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
                        [&](const Rotation& other) { return other.pattern == state.pattern; })) {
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

    // Moves a rotation's cursor to its next free translation, in rows along X.
    std::atomic<bool> interrupted { false };
    const auto advance = [&](Rotation& state) {
        const std::uint64_t row = state.legal[0], rows = state.legal[1], layers = state.legal[2];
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
                    bool free = true;
                    for (const auto step : state.steps) {
                        if (cells[x + step]) {
                            free = false;
                            break;
                        }
                    }
                    if (free) {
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
        std::vector<Rotation*> pending;
        for (auto& state : states) {
            if (!state.settled && state.cursor < cell_count(state.legal)) {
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
        Rotation* best = nullptr;
        std::array<std::uint64_t, 3> best_cell {};
        for (auto& state : states) {
            if (!state.settled) {
                continue;
            }
            const std::uint64_t row = state.legal[0], rows = state.legal[1];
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
        for (std::size_t axis = 0; axis != 3; ++axis) {
            pose.translation_mm[axis] =
                best->origin[axis] +
                pitch * static_cast<double>(best->low[axis] + static_cast<std::int64_t>(best_cell[2 - axis]));
        }
        pose.rotation_xyzw = best->quaternion;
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
