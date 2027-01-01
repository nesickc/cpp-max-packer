#include "repack.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <variant>

#include "box_cells.hpp"

namespace spectrapack::solver::detail {
namespace {

// Fruitless trials per copy of the layout before giving up: a small layout has few
// ways to be rebuilt, and goes through them in a moment.
constexpr std::uint64_t kTrialsPerCopy = 200;
// The most copies taken out at once.
constexpr std::size_t kHole = 8;

// A copy and the cells of the box grid it blocks (grown by the pair clearance).
struct Placed {
    geometry::CopyPose pose;
    std::vector<std::uint32_t> cells;
    Cell low {}, high {};  // the cells' bounds
    // How a refilled copy was found, to look at its place again in a changed layout.
    const RotationCells* part {};
    std::size_t base {};
};
using Copy = std::shared_ptr<const Placed>;
using Layout = std::vector<Copy>;

struct Random {
    std::uint64_t state;
    std::uint64_t next() noexcept
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    std::size_t below(std::size_t count) noexcept { return static_cast<std::size_t>((next() >> 11) % count); }
};

// One rotation's walk over the translations that touch the hole, from a random
// corner of the box and with a random slowest axis.
struct Walk {
    const RotationCells* part {};
    const Grid* grown {};
    Cell from {}, to {}, at {};  // distances from the starting walls, by axis
    bool found {}, done {};
};

Copy placed_copy(const Grid& box, const Grid& drawn, geometry::CopyPose pose)
{
    auto copy = std::make_shared<Placed>();
    copy->pose = std::move(pose);
    for (std::size_t axis = 0; axis != 3; ++axis) {
        copy->low[axis] = std::max<std::int64_t>(0, drawn.first[axis] - box.first[axis]);
        copy->high[axis] =
            std::min<std::int64_t>(box.shape[axis], drawn.first[axis] - box.first[axis] + drawn.shape[axis]) - 1;
    }
    cells_in_box(box, drawn, [&](std::size_t index) { copy->cells.push_back(static_cast<std::uint32_t>(index)); });
    copy->cells.shrink_to_fit();
    return copy;
}

}  // namespace

RepackStats repack(const geometry::ValidationContext& context, std::vector<geometry::CopyPose>& layout,
                   std::span<const geometry::Quaternion> rotations, const GapFillRequest& request,
                   std::uint64_t round, const RunControl& control,
                   const std::function<CompactionVerdict(const std::vector<geometry::CopyPose>&)>& accept)
{
    RepackStats stats;
    const std::uint32_t threads = std::max<std::uint32_t>(1, request.threads);
    if (layout.empty() || layout.size() >= request.capacity) {
        stats.outcome = "REPACK_UNAVAILABLE";
        return stats;
    }
    BoxCells box;
    if (const auto failure = draw_box(context, rotations, request, threads + 1, control, box); !failure.empty()) {
        stats.outcome = failure;
        return stats;
    }
    stats.pitch_mm = box.pitch;
    stats.working_bytes_peak = box.working_bytes;
    const auto mesh = context.object()->mesh();
    const double pair = context.constraints().pair_clearance_mm;
    std::vector<Grid> grown(box.rotations.size());
    run_jobs(threads, grown.size(), [&](std::size_t job) {
        const auto& part = box.rotations[job];
        grown[job] = solid_cells(mesh, part.quaternion, part.origin, box.pitch, pair);
    });
    Layout shared(layout.size());
    run_jobs(threads, shared.size(), [&](std::size_t job) {
        if (control.poll() != runtime::StopCause::none) {
            return;
        }
        const auto& pose = layout[job];
        shared[job] = placed_copy(box.blocked,
                                  solid_cells(mesh, pose.rotation_xyzw, pose.translation_mm, box.pitch, pair), pose);
    });
    if (control.poll() != runtime::StopCause::none) {
        stats.outcome = "REPACK_INTERRUPTED";
        return stats;
    }
    std::unordered_set<std::string> ids;
    std::uint64_t largest = 0;
    for (const auto& copy : shared) {
        ids.insert(copy->pose.copy_id);
        stats.working_bytes_peak += copy->cells.capacity() * sizeof(std::uint32_t);
        largest = std::max<std::uint64_t>(largest, copy->cells.size() * sizeof(std::uint32_t));
    }
    // Trials hold a second set of cells for the copies they try.
    stats.working_bytes_peak += largest * 64 * threads;
    if (stats.working_bytes_peak > request.max_working_bytes) {
        stats.outcome = "REPACK_MEMORY";
        return stats;
    }

    std::mutex mutex;  // guards everything down to `serial`
    Layout best = shared;
    std::uint64_t version = 1;
    std::uint64_t serial = layout.size();
    std::atomic<bool> halt { false };
    std::atomic<std::uint64_t> trials { 0 };
    // When to give up, set anew at every gain.
    std::atomic<std::uint64_t> last_trial { 0 };
    std::atomic<runtime::Clock::time_point> last_time { runtime::Clock::time_point::max() };
    const auto gained = [&](std::size_t copies) {
        last_trial.store(trials.load() + kTrialsPerCopy * copies);
        if (control.deadline) {
            const auto now = control.now();
            last_time.store(now + (*control.deadline - now) / (stats.accepted ? 2 : 4));
        }
    };
    gained(shared.size());

    const auto work = [&](std::size_t worker) {
        Random random { 88172645463325252ULL + 0x9E3779B97F4A7C15ULL * (worker + threads * round) };
        // How many copies reach each cell, and one for a wall, so that a copy can be taken out.
        auto counts = box.blocked.cells;
        Layout mine;
        std::uint64_t seen = 0;
        const auto add = [&](const Placed& copy) {
            for (const auto cell : copy.cells) {
                ++counts[cell];
            }
        };
        const auto take = [&](const Placed& copy) {
            for (const auto cell : copy.cells) {
                --counts[cell];
            }
        };
        const auto sync = [&](const Layout& now, std::uint64_t now_version) {
            std::unordered_set<const Placed*> kept;
            for (const auto& copy : now) {
                kept.insert(copy.get());
            }
            for (const auto& copy : mine) {
                if (!kept.erase(copy.get())) {
                    take(*copy);
                }
            }
            for (const auto& copy : now) {
                if (kept.contains(copy.get())) {
                    add(*copy);
                }
            }
            mine = now;
            seen = now_version;
        };
        std::vector<Walk> walks;
        while (!halt.load(std::memory_order_relaxed) && control.poll() == runtime::StopCause::none &&
               trials.load(std::memory_order_relaxed) < last_trial.load(std::memory_order_relaxed) &&
               control.now() < last_time.load(std::memory_order_relaxed)) {
            {
                std::unique_lock lock(mutex);
                if (seen != version) {
                    const auto now = shared;
                    const auto now_version = version;
                    lock.unlock();
                    sync(now, now_version);
                }
            }
            ++trials;
            // Take out the copies nearest to a random point.
            Cell point {};
            for (std::size_t axis = 0; axis != 3; ++axis) {
                point[axis] = static_cast<std::int64_t>(random.below(box.blocked.shape[axis]));
            }
            std::vector<std::pair<std::int64_t, std::size_t>> order;
            for (std::size_t index = 0; index != mine.size(); ++index) {
                std::int64_t distance = 0;
                for (std::size_t axis = 0; axis != 3; ++axis) {
                    const auto off = mine[index]->low[axis] + mine[index]->high[axis] - 2 * point[axis];
                    distance += off * off;
                }
                order.emplace_back(distance, index);
            }
            const auto removed = 1 + random.below(std::min(kHole, mine.size()));
            std::partial_sort(order.begin(), order.begin() + removed, order.end());
            order.resize(removed);
            Cell low = mine[order.front().second]->low, high = mine[order.front().second]->high;
            for (const auto& [distance, index] : order) {
                take(*mine[index]);
                for (std::size_t axis = 0; axis != 3; ++axis) {
                    low[axis] = std::min(low[axis], mine[index]->low[axis]);
                    high[axis] = std::max(high[axis], mine[index]->high[axis]);
                }
            }
            // Fill the hole greedily from a random corner, with random rotations left out.
            std::array<std::size_t, 3> axes { 0, 1, 2 };
            std::swap(axes[0], axes[random.below(3)]);
            std::swap(axes[1], axes[1 + random.below(2)]);
            const auto flips = random.below(8);
            const auto cell_of = [&](const Walk& walk) {
                Cell cell = walk.at;
                for (std::size_t axis = 0; axis != 3; ++axis) {
                    if (flips >> axis & 1) {
                        cell[axis] = walk.part->legal[axis] - 1 - cell[axis];
                    }
                }
                return cell;
            };
            walks.clear();
            const auto skip = random.below(box.rotations.size());
            for (std::size_t index = 0; index != box.rotations.size(); ++index) {
                if (index != skip && random.below(3) == 0) {
                    continue;
                }
                const auto& part = box.rotations[index];
                Walk walk { &part, &grown[index] };
                for (std::size_t axis = 0; axis != 3; ++axis) {
                    const std::int64_t last = std::int64_t { part.legal[axis] } - 1;
                    auto from = std::max<std::int64_t>(0, low[axis] - part.extent[axis] + 1);
                    auto to = std::min(last, high[axis]);
                    if (flips >> axis & 1) {
                        std::tie(from, to) = std::pair { last - to, last - from };
                    }
                    walk.from[axis] = from;
                    walk.to[axis] = to;
                    walk.done = walk.done || from > to;
                }
                walk.at = walk.from;
                if (!walk.done) {
                    walks.push_back(walk);
                }
            }
            const auto advance = [&](Walk& walk) {
                const auto [slow, middle, fast] = axes;
                const std::array<std::int64_t, 3> stride { 1, box.blocked.shape[0],
                                                           std::int64_t { box.blocked.shape[0] } * box.blocked.shape[1] };
                const std::int64_t step = flips >> fast & 1 ? -stride[fast] : stride[fast];
                for (; walk.at[slow] <= walk.to[slow]; ++walk.at[slow], walk.at[middle] = walk.from[middle]) {
                    for (; walk.at[middle] <= walk.to[middle]; ++walk.at[middle], walk.at[fast] = walk.from[fast]) {
                        if (halt.load(std::memory_order_relaxed) || control.poll() != runtime::StopCause::none) {
                            return false;
                        }
                        const auto cell = cell_of(walk);
                        const auto* cells = counts.data() + at(box.blocked.shape, cell[0], cell[1], cell[2]);
                        for (; walk.at[fast] <= walk.to[fast]; ++walk.at[fast], cells += step) {
                            if (walk.part->free(cells)) {
                                walk.found = true;
                                return true;
                            }
                        }
                    }
                }
                walk.done = true;
                return true;
            };
            Layout refill;
            bool running = true;
            while (running) {
                Walk* first = nullptr;
                for (auto& walk : walks) {
                    if (!walk.done && !walk.found && !advance(walk)) {
                        running = false;
                        break;
                    }
                    if (!walk.done && (!first || std::tuple { walk.at[axes[0]], walk.at[axes[1]], walk.at[axes[2]] } <
                                                     std::tuple { first->at[axes[0]], first->at[axes[1]],
                                                                  first->at[axes[2]] })) {
                        first = &walk;
                    }
                }
                if (!running || !first) {
                    break;
                }
                const auto cell = cell_of(*first);
                auto drawn = Grid { first->grown->first, first->grown->shape, {} };
                geometry::CopyPose pose;
                pose.translation_mm = first->part->translation(cell, box.pitch);
                pose.rotation_xyzw = first->part->quaternion;
                for (std::size_t axis = 0; axis != 3; ++axis) {
                    drawn.first[axis] += first->part->low[axis] + cell[axis];
                }
                drawn.cells = first->grown->cells;
                auto copy = std::const_pointer_cast<Placed>(placed_copy(box.blocked, drawn, std::move(pose)));
                copy->part = first->part;
                copy->base = at(box.blocked.shape, cell[0], cell[1], cell[2]);
                add(*copy);
                refill.push_back(std::move(copy));
                for (auto& walk : walks) {
                    walk.found = false;
                }
            }
            const auto undo = [&] {
                for (const auto& copy : refill) {
                    take(*copy);
                }
                for (const auto& [distance, index] : order) {
                    add(*mine[index]);
                }
            };
            if (!running || refill.size() < removed) {
                undo();
                continue;
            }
            std::unique_lock lock(mutex);
            if (halt.load()) {
                break;
            }
            if (seen != version) {
                // Another thread changed the layout meanwhile: the move still
                // stands if its hole and the places it found are as they were.
                undo();
                const auto before = mine;
                sync(shared, version);
                bool same = true;
                for (const auto& [distance, index] : order) {
                    same = same && index < mine.size() && mine[index] == before[index];
                }
                if (!same) {
                    continue;
                }
                for (const auto& [distance, index] : order) {
                    take(*mine[index]);
                }
                for (std::size_t index = 0; index != refill.size() && same; ++index) {
                    same = refill[index]->part->free(counts.data() + refill[index]->base);
                }
                for (const auto& copy : refill) {
                    add(*copy);
                }
                if (!same) {
                    undo();
                    continue;
                }
            }
            for (std::size_t index = 0; index != refill.size(); ++index) {
                do {
                    std::const_pointer_cast<Placed>(refill[index])->pose.copy_id = "repack-" + std::to_string(serial++);
                } while (ids.contains(refill[index]->pose.copy_id));
                if (index < removed) {
                    mine[order[index].second] = refill[index];
                }
                else {
                    mine.push_back(refill[index]);
                }
            }
            shared = mine;
            seen = ++version;
            ++stats.moves;
            if (shared.size() <= best.size()) {
                continue;
            }
            std::vector<geometry::CopyPose> proposal;
            for (const auto& copy : shared) {
                proposal.push_back(copy->pose);
            }
            ++stats.proposals;
            const auto verdict = accept(proposal);
            if (verdict == CompactionVerdict::accepted) {
                ++stats.accepted;
                best = shared;
                layout = std::move(proposal);
                gained(best.size());
                if (best.size() >= request.capacity) {
                    halt.store(true);
                }
            }
            else if (verdict == CompactionVerdict::stop) {
                halt.store(true);
            }
            else {
                shared = best;
                ++version;
            }
        }
    };
    std::vector<std::thread> others;
    for (std::size_t worker = 1; worker < threads; ++worker) {
        others.emplace_back(work, worker);
    }
    work(0);
    for (auto& other : others) {
        other.join();
    }
    stats.trials = trials.load();
    stats.outcome = halt.load()                                      ? "REPACK_STOPPED"
                    : control.poll() != runtime::StopCause::none ? "REPACK_INTERRUPTED"
                                                                 : "REPACK_EXHAUSTED";
    return stats;
}

}  // namespace spectrapack::solver::detail
