#include "spectrapack/geometry/import.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <sstream>
#include <unordered_map>
#include <utility>

#include "envelope.hpp"
#include "exact_predicates.hpp"
#include "export_validation_internal.hpp"
#include "import_admission.hpp"
#include "operation_checks.hpp"
#include "reconstruction.hpp"
#include "solid_analysis.hpp"

namespace spectrapack::geometry {
namespace {

namespace exact = spectrapack::geometry::detail::exact;

struct ParsedMesh {
  std::vector<Vec3> vertices;
  std::vector<Triangle> triangles;
  Bounds bounds{};
  StlEncoding encoding{};
};

struct VecKey {
  std::uint64_t x{};
  std::uint64_t y{};
  std::uint64_t z{};
  bool operator==(const VecKey&) const = default;
};

struct VecHash {
  static std::uint64_t mix(std::uint64_t value) noexcept {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31U);
  }

  std::size_t operator()(const VecKey& key) const noexcept {
    const std::uint64_t combined = mix(
        mix(key.x) ^ std::rotl(mix(key.y), 21) ^ std::rotl(mix(key.z), 42));
    if constexpr (sizeof(std::size_t) < sizeof(combined)) {
      return static_cast<std::size_t>(combined ^ (combined >> 32U));
    }
    return static_cast<std::size_t>(combined);
  }
};

ImportFailure input_failure(
    std::string reason, std::string message,
    std::optional<std::uint64_t> offset = std::nullopt) {
  return {"INVALID_STL", std::move(reason), std::move(message), offset};
}

ImportFailure resource_failure(std::string reason, std::string message) {
  return {"MEMORY_LIMIT", std::move(reason), std::move(message), std::nullopt};
}

ImportFailure settings_failure(std::string reason, std::string message) {
  return {"INVALID_SETTINGS", std::move(reason), std::move(message), std::nullopt};
}

bool finite(const Vec3& point) {
  return std::isfinite(point[0]) && std::isfinite(point[1]) && std::isfinite(point[2]);
}

void extend(Bounds& bounds, const Vec3& point, bool& first) {
  if (first) {
    bounds.min = point;
    bounds.max = point;
    first = false;
    return;
  }
  for (std::size_t axis = 0; axis != 3; ++axis) {
    bounds.min[axis] = std::min(bounds.min[axis], point[axis]);
    bounds.max[axis] = std::max(bounds.max[axis], point[axis]);
  }
}

std::uint32_t read_u32(std::span<const std::byte> bytes, std::size_t at) {
  return std::uint32_t(std::to_integer<unsigned char>(bytes[at])) |
         (std::uint32_t(std::to_integer<unsigned char>(bytes[at + 1])) << 8U) |
         (std::uint32_t(std::to_integer<unsigned char>(bytes[at + 2])) << 16U) |
         (std::uint32_t(std::to_integer<unsigned char>(bytes[at + 3])) << 24U);
}

float read_f32(std::span<const std::byte> bytes, std::size_t at) {
  return std::bit_cast<float>(read_u32(bytes, at));
}

std::variant<ParsedMesh, ImportFailure> parse_binary(std::span<const std::byte> bytes, std::uint32_t count,
                                                     const runtime::OperationControl& control)
{
    ParsedMesh result;
    result.encoding = StlEncoding::binary;
    result.vertices.reserve(static_cast<std::size_t>(count) * 3U);
    result.triangles.reserve(count);
    bool first = true;
    for (std::uint32_t face = 0; face != count; ++face) {
        if ((face & 255U) == 0) {
            detail::operation_checkpoint(control);
        }
        const auto base = std::size_t { 84 } + std::size_t { 50 } * face;
        Triangle triangle {};
        for (int vertex = 0; vertex != 3; ++vertex) {
            Vec3 point { static_cast<double>(read_f32(bytes, base + 12 + vertex * 12)),
                         static_cast<double>(read_f32(bytes, base + 16 + vertex * 12)),
                         static_cast<double>(read_f32(bytes, base + 20 + vertex * 12)) };
            if (!finite(point)) {
                return input_failure("NONFINITE_COORDINATE", "Binary STL contains a non-finite vertex.",
                                     base + 12 + vertex * 12);
            }
            triangle[vertex] = static_cast<std::uint32_t>(result.vertices.size());
            result.vertices.push_back(point);
            extend(result.bounds, point, first);
        }
        result.triangles.push_back(triangle);
    }
    return result;
}

bool next(std::istringstream& input, std::string& word) {
  return static_cast<bool>(input >> word);
}

bool number(std::istringstream& input, double& value) {
  std::string token;
  if (!next(input, token)) return false;
  std::string_view view(token);
  if (!view.empty() && view.front() == '+') {
    view.remove_prefix(1);
    if (!view.empty() && (view.front() == '+' || view.front() == '-')) return false;
  }
  if (view.empty()) return false;
  const auto [end, error] = std::from_chars(
      view.data(), view.data() + view.size(), value, std::chars_format::general);
  return error == std::errc{} && end == view.data() + view.size() && std::isfinite(value);
}

std::variant<ParsedMesh, ImportFailure> parse_ascii(std::span<const std::byte> bytes, const ImportLimits& limits,
                                                    const runtime::OperationControl& control)
{
    const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::istringstream input(text);
    input.imbue(std::locale::classic());
    ParsedMesh result;
    result.encoding = StlEncoding::ascii;
    bool first = true;
    bool saw_solid = false;
    std::string word;

    while (next(input, word)) {
        if (word != "solid") {
            return input_failure("MALFORMED_ASCII",
                                 saw_solid ? "ASCII STL must begin each section with solid."
                                           : "Not an STL: the file is neither a binary STL nor text beginning with solid.");
        }
        saw_solid = true;
        std::string ignored;
        std::getline(input, ignored);
        bool closed = false;
        while (next(input, word)) {
            detail::operation_checkpoint(control);
            if (word == "endsolid") {
                std::getline(input, ignored);
                closed = true;
                break;
            }
            if (word != "facet" || !next(input, word) || word != "normal") {
                return input_failure("MALFORMED_ASCII", "Expected facet normal.");
            }
            if (result.triangles.size() >= limits.max_triangles ||
                result.vertices.size() > std::numeric_limits<std::uint32_t>::max() - 3ULL) {
                return resource_failure("TRIANGLE_COUNT", "ASCII STL exceeds the triangle limit.");
            }
            double normal {};
            if (!number(input, normal) || !number(input, normal) || !number(input, normal)) {
                return input_failure("MALFORMED_ASCII", "Facet normal is malformed.");
            }
            if (!next(input, word) || word != "outer" || !next(input, word) || word != "loop") {
                return input_failure("MALFORMED_ASCII", "Expected outer loop.");
            }

            Triangle triangle {};
            for (int vertex = 0; vertex != 3; ++vertex) {
                if (!next(input, word) || word != "vertex") {
                    return input_failure("MALFORMED_ASCII", "Expected exactly three vertices.");
                }
                Vec3 point {};
                if (!number(input, point[0]) || !number(input, point[1]) || !number(input, point[2])) {
                    return input_failure("NONFINITE_COORDINATE", "A vertex is malformed or non-finite.");
                }
                triangle[vertex] = static_cast<std::uint32_t>(result.vertices.size());
                result.vertices.push_back(point);
                extend(result.bounds, point, first);
            }
            if (!next(input, word) || word != "endloop" || !next(input, word) || word != "endfacet") {
                return input_failure("MALFORMED_ASCII", "Facet terminator is missing.");
            }
            result.triangles.push_back(triangle);
        }
        if (!closed) {
            return input_failure("TRUNCATED_STL", "ASCII STL ends before endsolid.");
        }
    }
    if (!saw_solid || result.triangles.empty()) {
        return input_failure("MALFORMED_ASCII", "ASCII STL has no facets.");
    }
    return result;
}

std::variant<ParsedMesh, ImportFailure> parse(std::span<const std::byte> bytes, const ImportLimits& limits,
                                              const runtime::OperationControl& control)
{
    if (bytes.size() > limits.max_source_bytes) {
        return resource_failure("SOURCE_BYTES", "STL source exceeds the byte limit.");
    }
    if (bytes.size() >= 84) {
        const auto count = read_u32(bytes, 80);
        const auto available = bytes.size() - 84;
        if (std::uint64_t(count) <= std::numeric_limits<std::size_t>::max() / 50ULL &&
            std::size_t(count) * 50ULL == available) {
            if (count > limits.max_triangles ||
                std::uint64_t(count) * 3ULL > std::numeric_limits<std::uint32_t>::max()) {
                return resource_failure("TRIANGLE_COUNT", "Binary STL exceeds the triangle limit.");
            }
            return parse_binary(bytes, count, control);
        }
    }
    // Text has no NUL bytes; a binary STL has them in its count, floats and attribute
    // words. One whose size is not what its header declares is named as such instead of
    // being read as text.
    const auto head = bytes.first(std::min<std::size_t>(bytes.size(), 1024));
    if (std::find(head.begin(), head.end(), std::byte{0}) != head.end()) {
        if (bytes.size() < 84) {
            return input_failure("TRUNCATED_STL", "Binary STL is shorter than its 84-byte header.");
        }
        const std::uint64_t declared = read_u32(bytes, 80);
        return input_failure("TRUNCATED_STL",
                             "Binary STL declares " + std::to_string(declared) + " triangles (" +
                                 std::to_string(84ULL + 50ULL * declared) + " bytes) but the file has " +
                                 std::to_string(bytes.size()) + " bytes: it is truncated or damaged.");
    }
    return parse_ascii(bytes, limits, control);
}

double normalize_zero(double value) {
  return value == 0.0 ? 0.0 : value;
}

Vec3 normalize_zero(Vec3 value) {
  for (auto& coordinate : value) coordinate = normalize_zero(coordinate);
  return value;
}

std::uint64_t canonical(double value) {
  return std::bit_cast<std::uint64_t>(normalize_zero(value));
}

VecKey key(const Vec3& point) {
  return {canonical(point[0]), canonical(point[1]), canonical(point[2])};
}

Triangle cyclic_key(Triangle face) {
  return std::min({
      face,
      Triangle{face[1], face[2], face[0]},
      Triangle{face[2], face[0], face[1]}});
}

std::variant<bool, ImportFailure> collinear(
    const Vec3& first, const Vec3& second, const Vec3& third,
    exact::WorkBudget& budget) {
  const auto result = exact::collinear3d(first, second, third, budget);
  if (result == exact::Truth::uncertain) {
    return resource_failure(
        "PREDICATE_WORK", "Exact cleanup exhausted its predicate-work limit.");
  }
  return result == exact::Truth::yes;
}

double unit_scale(const ImportOptions& options) {
  if (options.units == Units::mm) return 1.0;
  if (options.units == Units::inch) return 25.4;
  return options.custom_scale_mm;
}

}  // namespace

struct AssetDraft::Storage {
  std::vector<Vec3> vertices;
  std::vector<Triangle> triangles;
  Frame frame;
  AssetRole role{AssetRole::object};
  ImportReport report;
  ImportLimits limits;
  bool repair_candidate{};
  bool baked_world_coordinates_exact{};
};

struct RepairProposal::Storage {
  std::shared_ptr<const AssetDraft> original;
  std::shared_ptr<const AssetDraft> candidate;
  double tolerance_mm{};
  double max_displacement_mm{};
  RepairAlgorithm algorithm { RepairAlgorithm::weld };
};

struct AcceptedSolid::Storage {
  std::shared_ptr<const AssetDraft> accepted;
  std::shared_ptr<const RepairProposal> repair;
};

AssetDraft::AssetDraft(std::shared_ptr<const Storage> storage) noexcept
    : storage_(std::move(storage)) {}

RepairProposal::RepairProposal(std::shared_ptr<const Storage> storage) noexcept
    : storage_(std::move(storage)) {}

AcceptedSolid::AcceptedSolid(std::shared_ptr<const Storage> storage) noexcept
    : storage_(std::move(storage)) {}

MeshView AssetDraft::mesh() const noexcept {
  return {storage_->vertices, storage_->triangles};
}

const Frame& AssetDraft::frame() const noexcept {
  return storage_->frame;
}

AssetRole AssetDraft::role() const noexcept {
  return storage_->role;
}

const ImportReport& AssetDraft::report() const noexcept {
  return storage_->report;
}

std::shared_ptr<const AssetDraft> RepairProposal::original() const noexcept {
  return storage_->original;
}

std::shared_ptr<const AssetDraft> RepairProposal::candidate() const noexcept {
  return storage_->candidate;
}

double RepairProposal::tolerance_mm() const noexcept {
  return storage_->tolerance_mm;
}
RepairAlgorithm RepairProposal::algorithm() const noexcept { return storage_->algorithm; }
std::optional<std::array<double, 2>> RepairProposal::envelope_parameters_mm() const noexcept
{
    if (algorithm() != RepairAlgorithm::packing_envelope) {
        return {};
    }
    const auto parameters = detail::envelope_parameters(*original()->report().mesh_bounds_mm);
    if (!parameters) {
        return {};
    }
    return std::array<double, 2> { parameters->alpha_mm, parameters->offset_mm };
}

double RepairProposal::max_displacement_mm() const noexcept {
  return storage_->max_displacement_mm;
}

std::optional<std::uint64_t> RepairProposal::resident_buffer_bytes() const noexcept
{
    const auto before = detail::ImportAccess::draft_payload_bytes(*original());
    const auto after = detail::ImportAccess::draft_payload_bytes(*candidate());
    if (!before || !after || *after > UINT64_MAX - *before) {
        return std::nullopt;
    }
    return *before + *after;
}

MeshView AcceptedSolid::mesh() const noexcept {
  return storage_->accepted->mesh();
}
bool AcceptedSolid::is_packing_envelope() const noexcept
{
    return storage_->repair && storage_->repair->algorithm() == RepairAlgorithm::packing_envelope;
}
MeshView AcceptedSolid::source_mesh() const noexcept
{
    return is_packing_envelope() ? storage_->repair->original()->mesh() : mesh();
}

const Frame& AcceptedSolid::frame() const noexcept {
  return storage_->accepted->frame();
}

AssetRole AcceptedSolid::role() const noexcept {
  return storage_->accepted->role();
}

const ImportReport& AcceptedSolid::report() const noexcept {
  return storage_->accepted->report();
}

Bounds AcceptedSolid::bounds_mm() const noexcept {
  return storage_->accepted->report().mesh_bounds_mm.value_or(Bounds{});
}

std::optional<std::uint64_t> AcceptedSolid::resident_buffer_bytes() const noexcept {
  if (!storage_ || !storage_->accepted) return std::nullopt;
  const auto accepted = detail::ImportAccess::draft_payload_bytes(*storage_->accepted);
  if (!accepted) return std::nullopt;
  std::uint64_t total = *accepted;
  if (storage_->repair) {
    const auto original = storage_->repair->original();
    if (original && original.get() != storage_->accepted.get()) {
      const auto bytes = detail::ImportAccess::draft_payload_bytes(*original);
      if (!bytes || *bytes > std::numeric_limits<std::uint64_t>::max() - total)
        return std::nullopt;
      total += *bytes;
    }
  }
  return total;
}

std::optional<RepresentationResidency> AcceptedSolid::representation_residency() const noexcept {
  if (!storage_ || !storage_->accepted) return std::nullopt;
  RepresentationResidency result;
  const auto append = [&](const std::shared_ptr<const AssetDraft>& draft) {
    const auto value = detail::ImportAccess::draft_payload_bytes(*draft);
    if (!value || result.count == result.blocks.size()) return false;
    result.blocks[result.count++] = {RepresentationResidentKind::accepted_draft_payload,
                                     draft->storage_.get(), *value};
    return true;
  };
  if (!append(storage_->accepted)) return std::nullopt;
  if (storage_->repair) {
    const auto original = storage_->repair->original();
    if (original && original.get() != storage_->accepted.get() && !append(original))
      return std::nullopt;
  }
  return result;
}

ImportAdmissionOutcome estimate_import_admission(std::span<const std::byte> bytes, const ImportLimits& limits,
                                                 const runtime::OperationControl& control)
{
    try {
        detail::operation_checkpoint(control);
        if (bytes.size() > limits.max_source_bytes) {
            return resource_failure("SOURCE_BYTES", "STL source exceeds the byte limit.");
        }
        std::uint64_t triangles = 0;
        bool binary = false;
        if (bytes.size() >= 84) {
            const auto count = read_u32(bytes, 80);
            binary = static_cast<std::uint64_t>(count) * 50 == bytes.size() - 84;
            if (binary) {
                triangles = count;
            }
        }
        if (!binary) {
            const auto white = [](unsigned char value) {
                return value == ' ' || value == '\t' || value == '\n' || value == '\r' || value == '\v' ||
                       value == '\f';
            };
            std::size_t start = 0;
            while (start != bytes.size()) {
                if ((start & 4095U) == 0) {
                    detail::operation_checkpoint(control);
                }
                if (white(std::to_integer<unsigned char>(bytes[start]))) {
                    ++start;
                    continue;
                }
                auto end = start;
                while (end != bytes.size() && !white(std::to_integer<unsigned char>(bytes[end]))) {
                    if ((end & 4095U) == 0) {
                        detail::operation_checkpoint(control);
                    }
                    ++end;
                }
                if (end - start == 5 && std::memcmp(bytes.data() + start, "facet", 5) == 0) {
                    ++triangles;
                }
                start = end;
            }
        }
        if (triangles > limits.max_triangles || triangles > std::numeric_limits<std::uint32_t>::max() / 3) {
            return resource_failure("TRIANGLE_COUNT", "STL exceeds the triangle limit.");
        }
        const auto bound =
            detail::import_payload_bound(triangles, binary ? 0 : bytes.size(), limits.max_diagnostic_examples);
        if (!bound) {
            return resource_failure("IMPORT_WORKING_BYTES", "Native import admission accounting overflowed.");
        }
        detail::operation_checkpoint(control);
        return ImportAdmission { *bound, triangles };
    }
    catch (const detail::OperationInterrupted& interrupted) {
        const auto code = detail::interruption_code(interrupted.cause);
        return ImportFailure { code, code, "Native import admission was interrupted.", {} };
    }
}

ImportOutcome<AssetDraft> detail::ImportAccess::inspect(std::span<const std::byte> bytes, const ImportOptions& options,
                                                        bool baked_world, detail::ImportAttemptStats* attempt_stats,
                                                        const runtime::OperationControl& control)
{
    if (attempt_stats) {
        *attempt_stats = {};
    }
    if (options.role != AssetRole::object && options.role != AssetRole::container) {
        return settings_failure("INVALID_ROLE", "Asset role is invalid.");
    }
    if (options.units != Units::mm && options.units != Units::inch && options.units != Units::custom) {
        return ImportFailure { "UNITS_REQUIRED", "INVALID_UNITS", "Units must be explicitly selected.", std::nullopt };
    }
    const double scale = unit_scale(options);
    if (!std::isfinite(scale) || scale <= 0.0) {
    return settings_failure("INVALID_SCALE", "Unit scale must be finite and positive.");
  }

  const auto admission = estimate_import_admission(bytes, options.limits, control);
  if (const auto* failure = std::get_if<ImportFailure>(&admission)) {
      return *failure;
  }
  if (std::get<ImportAdmission>(admission).working_bytes_upper_bound > options.limits.max_working_bytes) {
      return resource_failure("IMPORT_WORKING_BYTES", "Native import exceeds its admitted working-memory allowance.");
  }
  auto parsed_result = parse(bytes, options.limits, control);
  if (std::holds_alternative<ImportFailure>(parsed_result)) {
    return std::get<ImportFailure>(std::move(parsed_result));
  }
  ParsedMesh parsed = std::get<ParsedMesh>(std::move(parsed_result));

  auto storage = std::make_shared<AssetDraft::Storage>();
  storage->role = options.role;
  storage->limits = options.limits;
  storage->frame.source_bounds = parsed.bounds;
  storage->frame.unit_scale_mm = scale;
  for (std::size_t axis = 0; axis != 3; ++axis) {
        const double scaled_low = scale * parsed.bounds.min[axis];
        const double scaled_high = scale * parsed.bounds.max[axis];
        const double dimension = scaled_high - scaled_low;
        const double anchor = baked_world                            ? 0.0
                              : options.role == AssetRole::container ? scaled_low
                                                                     : scaled_low / 2.0 + scaled_high / 2.0;
        if (!std::isfinite(scaled_low) || !std::isfinite(scaled_high) || !std::isfinite(dimension) ||
            !std::isfinite(anchor)) {
            return settings_failure("FRAME_OVERFLOW", "Scaled source bounds are not finite and representable.");
        }
        storage->frame.dimensions_mm[axis] = normalize_zero(dimension);
        storage->frame.anchor_mm[axis] = normalize_zero(anchor);
  }

  std::unordered_map<VecKey, std::uint32_t, VecHash> source_index;
  std::vector<Vec3> source_vertices;
  std::vector<std::uint32_t> remap(parsed.vertices.size());
    CleanupCounts cleanup {};
    for (std::size_t index = 0; index != parsed.vertices.size(); ++index) {
        if ((index & 255U) == 0) {
            detail::operation_checkpoint(control);
        }
        const Vec3 point = normalize_zero(parsed.vertices[index]);
        const auto [position, inserted] =
            source_index.emplace(key(point), static_cast<std::uint32_t>(source_vertices.size()));
        if (inserted) {
            source_vertices.push_back(point);
        }
        else {
            ++cleanup.exact_vertices_merged;
        }
        remap[index] = position->second;
    }

    exact::WorkBudget cleanup_budget(options.limits.max_predicate_work, control);
    std::vector<Triangle> source_faces;
    std::map<Triangle, bool> seen_faces;
    std::uint64_t zero_area_faces = 0;
    std::uint64_t duplicate_faces = 0;
    for (const auto& parsed_face : parsed.triangles) {
        detail::operation_checkpoint(control);
        Triangle face { remap[parsed_face[0]], remap[parsed_face[1]], remap[parsed_face[2]] };
        auto zero =
            collinear(source_vertices[face[0]], source_vertices[face[1]], source_vertices[face[2]], cleanup_budget);
        if (std::holds_alternative<ImportFailure>(zero)) {
            if (attempt_stats) {
                attempt_stats->predicate_work = cleanup_budget.used();
            }
            return std::get<ImportFailure>(std::move(zero));
        }
        if (std::get<bool>(zero)) {
      ++zero_area_faces;
      ++cleanup.zero_area_faces_removed;
      continue;
    }
    if (!seen_faces.emplace(cyclic_key(face), true).second) {
      ++duplicate_faces;
      ++cleanup.duplicate_faces_removed;
      continue;
    }
    source_faces.push_back(face);
  }

    std::vector<bool> referenced(source_vertices.size());
    for (const auto& face : source_faces) {
        for (const auto vertex : face) {
            referenced[vertex] = true;
        }
    }
    std::vector<std::uint32_t> compact(source_vertices.size());
    std::vector<Vec3> compact_source;
    for (std::uint32_t index = 0; index != source_vertices.size(); ++index) {
        if ((index & 255U) == 0) {
            detail::operation_checkpoint(control);
        }
        if (!referenced[index]) {
            continue;
        }
        compact[index] = static_cast<std::uint32_t>(compact_source.size());
        compact_source.push_back(source_vertices[index]);
    }
    for (auto& face : source_faces) {
        for (auto& vertex : face) {
            vertex = compact[vertex];
        }
    }

    std::unordered_map<VecKey, std::uint32_t, VecHash> local_index;
  storage->vertices.reserve(compact_source.size());
  for (const auto& source : compact_source) {
      detail::operation_checkpoint(control);
      Vec3 local {};
      for (std::size_t axis = 0; axis != 3; ++axis) {
          const double scaled = scale * source[axis];
          local[axis] = normalize_zero(baked_world ? scaled : scaled - storage->frame.anchor_mm[axis]);
      }
        if (!finite(local)) {
            return settings_failure("FRAME_OVERFLOW", "A local coordinate is not finite and representable.");
        }
        if (!local_index.emplace(key(local), static_cast<std::uint32_t>(storage->vertices.size())).second) {
            return settings_failure("FRAME_PRECISION_LOSS",
                                    "Unit conversion collapses distinct retained source vertices.");
        }
        storage->vertices.push_back(local);
    }
    storage->triangles = source_faces;
    for (const auto& face : storage->triangles) {
        auto collapsed = collinear(storage->vertices[face[0]], storage->vertices[face[1]], storage->vertices[face[2]],
                                   cleanup_budget);
        if (std::holds_alternative<ImportFailure>(collapsed)) {
            if (attempt_stats) {
                attempt_stats->predicate_work = cleanup_budget.used();
            }
            return std::get<ImportFailure>(std::move(collapsed));
        }
        if (std::get<bool>(collapsed)) {
            if (attempt_stats) {
                attempt_stats->predicate_work = cleanup_budget.used();
            }
            return settings_failure("FRAME_PRECISION_LOSS", "Unit conversion collapses a positive-area source face.");
        }
    }

    const auto source_triangle_count = parsed.triangles.size();
    const auto source_encoding = parsed.encoding;
    storage->baked_world_coordinates_exact = baked_world;
    if (baked_world) {
        if (storage->frame.anchor_mm != Vec3 { 0, 0, 0 } || storage->vertices.size() != compact_source.size()) {
            storage->baked_world_coordinates_exact = false;
        }
        for (std::size_t vertex = 0; vertex != storage->vertices.size(); ++vertex) {
            storage->baked_world_coordinates_exact =
                storage->baked_world_coordinates_exact && storage->vertices[vertex] == compact_source[vertex];
        }
    }
    // The admission table uses max(parser/dedup, analyzer), so no parser heap
    // payload may cross this boundary. Scalars/certificates preserve reports.
    decltype(parsed.vertices) {}.swap(parsed.vertices);
    decltype(parsed.triangles) {}.swap(parsed.triangles);
    decltype(source_index) {}.swap(source_index);
    decltype(source_vertices) {}.swap(source_vertices);
    decltype(remap) {}.swap(remap);
    decltype(source_faces) {}.swap(source_faces);
    decltype(seen_faces) {}.swap(seen_faces);
    decltype(referenced) {}.swap(referenced);
    decltype(compact) {}.swap(compact);
    decltype(compact_source) {}.swap(compact_source);
    decltype(local_index) {}.swap(local_index);

    detail::SolidAnalysis analysis;
    if (options.envelope_source_only) {
        if (options.role != AssetRole::object || baked_world) {
            return settings_failure("INVALID_ROLE", "Surface-only preparation is limited to envelope object sources.");
        }
        auto& report = analysis.report;
        report.vertex_count = storage->vertices.size();
        report.triangle_count = storage->triangles.size();
        Bounds bounds;
        bool first = true;
        for (const auto& point : storage->vertices) {
            detail::operation_checkpoint(control);
            extend(bounds, point, first);
        }
        if (!first) {
            report.mesh_bounds_mm = bounds;
        }
        report.issues.push_back({ "ENVELOPE_SOURCE_SURFACE",
                                  "Source retained as a surface; only the certified envelope authorizes packing.",
                                  {},
                                  {},
                                  {} });
    }
    else {
        analysis = detail::analyze_solid({ storage->vertices, storage->triangles }, options.limits, cleanup_budget,
                                         baked_world ? exact::TriangleRelationPolicy::projected_separation_v1
                                                     : exact::TriangleRelationPolicy::legacy,
                                         baked_world && attempt_stats ? &attempt_stats->projected : nullptr);
    }
    detail::operation_checkpoint(control);
    storage->report = std::move(analysis.report);
    if (attempt_stats) {
        attempt_stats->predicate_work = storage->report.predicate_work;
        attempt_stats->candidate_pair_tests = storage->report.candidate_pair_tests;
    }
    storage->report.encoding = source_encoding;
    storage->report.source_byte_size = bytes.size();
    storage->report.source_triangle_count = source_triangle_count;
    storage->report.cleanup = cleanup;
    storage->report.zero_area_faces = zero_area_faces;
    storage->report.duplicate_faces = duplicate_faces;
    if (storage->report.validity == Validity::valid) {
        for (std::size_t face = 0; face != storage->triangles.size(); ++face) {
            if (analysis.flip_faces[face] != 0) {
                std::swap(storage->triangles[face][1], storage->triangles[face][2]);
                ++storage->report.cleanup.faces_reoriented;
            }
        }
    }
    if (baked_world && storage->report.validity != Validity::indeterminate &&
        (storage->report.source_triangle_count != storage->report.triangle_count ||
         cleanup.zero_area_faces_removed != 0 || cleanup.duplicate_faces_removed != 0 ||
         storage->report.cleanup.faces_reoriented != 0)) {
        storage->report.validity = Validity::invalid;
    }
    return std::shared_ptr<const AssetDraft>(new AssetDraft(std::move(storage)));
}
ImportOutcome<AssetDraft> inspect_stl(std::span<const std::byte> bytes, const ImportOptions& options,
                                      const runtime::OperationControl& control)
{
    try {
        control.phase(runtime::Phase::preparing);
        detail::operation_checkpoint(control);
        auto result = detail::ImportAccess::inspect(bytes, options, false, nullptr, control);
        detail::operation_checkpoint(control);
        return result;
    }
    catch (const detail::OperationInterrupted& interrupted) {
        const auto code = detail::interruption_code(interrupted.cause);
        return ImportFailure { code, code, "Native preparation was interrupted.", {} };
    }
}

namespace detail {
ImportOutcome<AssetDraft> inspect_baked_world_draft(std::span<const std::byte> bytes, const ImportLimits& limits,
                                                    ImportAttemptStats& stats, const runtime::OperationControl& control)
{
    try {
        operation_checkpoint(control);
        auto result =
            ImportAccess::inspect(bytes, { AssetRole::object, Units::mm, 1.0, limits }, true, &stats, control);
        operation_checkpoint(control);
        return result;
    }
    catch (const OperationInterrupted& interrupted) {
        const auto code = interruption_code(interrupted.cause);
        return ImportFailure { code, code, "Native export preparation was interrupted.", {} };
    }
}

bool ImportAccess::baked_world_coordinates_exact(const AssetDraft& draft) noexcept
{
    return draft.storage_ && draft.storage_->baked_world_coordinates_exact;
}

std::optional<std::uint64_t> ImportAccess::draft_payload_bytes(const AssetDraft& draft) noexcept {
  if (!draft.storage_) return std::nullopt;
  std::uint64_t total{};
  const auto add_capacity = [&](std::size_t count, std::size_t width) noexcept {
    if (count != 0 && width > std::numeric_limits<std::uint64_t>::max() / count)
      return false;
    const auto bytes = static_cast<std::uint64_t>(count) * width;
    if (bytes > std::numeric_limits<std::uint64_t>::max() - total) return false;
    total += bytes;
    return true;
  };
  const auto& owned = *draft.storage_;
  if (!add_capacity(owned.vertices.capacity(), sizeof(Vec3)) ||
      !add_capacity(owned.triangles.capacity(), sizeof(Triangle)) ||
      !add_capacity(owned.report.shells.capacity(), sizeof(ShellRecord)) ||
      !add_capacity(owned.report.issues.capacity(), sizeof(ImportIssue)))
    return std::nullopt;
  for (const auto& issue : owned.report.issues) {
    const auto add_string = [&](const std::string& value) noexcept {
      const auto data = reinterpret_cast<std::uintptr_t>(value.data());
      const auto begin = reinterpret_cast<std::uintptr_t>(&value);
      if (data >= begin && data < begin + sizeof(value)) return true;
      return value.capacity() != std::numeric_limits<std::size_t>::max() &&
             add_capacity(value.capacity() + 1, sizeof(char));
    };
    if (!add_string(issue.reason) || !add_string(issue.message)) return std::nullopt;
  }
  return total;
}
}  // namespace detail

ImportAdmissionOutcome estimate_repair_admission(const AssetDraft& original, const RepairOptions& options,
                                                 const runtime::OperationControl& control)
{
    try {
        detail::operation_checkpoint(control);
        const auto mesh = original.mesh();
        if (mesh.triangles.size() > std::numeric_limits<std::uint64_t>::max() / 3 ||
            mesh.vertices.size() > mesh.triangles.size() * 3) {
            return resource_failure("WELD_WORKING_BYTES", "The draft has an unrepresentable retained vertex bound.");
        }
        const auto bound =
            detail::import_payload_bound(mesh.triangles.size(), 0, original.storage_->limits.max_diagnostic_examples);
        const auto retained = detail::ImportAccess::draft_payload_bytes(original);
        if (!bound || !retained || *retained > std::numeric_limits<std::uint64_t>::max() - *bound) {
            return resource_failure("WELD_WORKING_BYTES", "Native repair admission accounting overflowed.");
        }
        if (options.algorithm == RepairAlgorithm::packing_envelope) {
            const auto parameters = original.role() == AssetRole::object && original.report().mesh_bounds_mm
                                        ? detail::envelope_parameters(*original.report().mesh_bounds_mm)
                                        : std::nullopt;
            if (!parameters) {
                return settings_failure("ENVELOPE_BOUNDS", "Only finite object geometry supports packing envelopes.");
            }
            const auto output =
                detail::import_payload_bound(500'000, 0, original.storage_->limits.max_diagnostic_examples);
            if (!output || mesh.triangles.size() > UINT64_MAX / 1024) {
                return resource_failure("ENVELOPE_MEMORY", "Envelope memory estimate overflowed.");
            }
            // The wrap's search trees hold about 280 bytes per piece (measured, Release),
            // on top of 256 MiB for the bounded refinement. Counting stops at the
            // pieces the allowance could not hold, or at 2^32 where there is none.
            constexpr std::uint64_t piece_bytes = 320;
            const auto allowance = std::min(original.storage_->limits.max_working_bytes, options.max_working_bytes);
            const auto pieces = detail::envelope_search_pieces(
                mesh, parameters->alpha_mm, std::min<std::uint64_t>(allowance / piece_bytes, 1ULL << 32), control);
            if (!pieces) {
                return resource_failure("ENVELOPE_MEMORY",
                                        "The model's large triangles need more memory than a packing envelope may use.");
            }
            const auto scratch = std::max({ *output, (512ULL << 20) + mesh.triangles.size() * 1024,
                                            (256ULL << 20) + *pieces * piece_bytes });
            if (*retained > UINT64_MAX - scratch) {
                return resource_failure("ENVELOPE_MEMORY", "Envelope memory estimate overflowed.");
            }
            return ImportAdmission { *retained + scratch, 500'000 };
        }
        if (options.algorithm == RepairAlgorithm::manifold_reconstruct) {
            if (!original.report().mesh_bounds_mm) {
                return settings_failure("REPAIR_BOUNDS", "Repair requires finite mesh bounds.");
            }
            const auto samples =
                detail::reconstruction_samples(*original.report().mesh_bounds_mm, options.tolerance_mm);
            if (!samples) {
                return resource_failure(
                    "REPAIR_GRID_LIMIT",
                    "Reconstruction exceeds one million samples. Choose a larger repair resolution.");
            }
            const auto output_bound = detail::import_payload_bound(std::min<std::uint64_t>(1'000'000, *samples * 24), 0,
                                                                   original.storage_->limits.max_diagnostic_examples);
            // Grid/library phase is isolated from subsequent exact analysis.
            // Reserve scanline work plus a conservative per-sample library envelope.
            // At most one crossing per source triangle/sample line. Three
            // doubles per hit cover retained capacity plus growth overlap.
            const auto hits = std::min<std::uint64_t>(50'000'000, mesh.triangles.size() * *samples);
            // Scanlines are released before LevelSet runs; charge the larger
            // phase, including the field and per-line vector owners.
            const auto kernel = std::max(*samples * 4096, hits * 24 + *samples * 36);
            const auto scratch = std::max(kernel, *output_bound);
            if (scratch > UINT64_MAX - *retained) {
                return resource_failure("REPAIR_WORKING_BYTES", "Repair admission overflowed.");
            }
            return ImportAdmission { scratch + *retained, std::min<std::uint64_t>(1'000'000, *samples * 24) };
        }
        return ImportAdmission { *bound + *retained, mesh.triangles.size() };
    }
    catch (const detail::OperationInterrupted& interrupted) {
        const auto code = detail::interruption_code(interrupted.cause);
        return ImportFailure { code, code, "Native repair admission was interrupted.", {} };
    }
}

ImportOutcome<RepairProposal> propose_repair(std::shared_ptr<const AssetDraft> original, const RepairOptions& options,
                                             const runtime::OperationControl& control)
{
    try {
        control.phase(runtime::Phase::preparing);
        detail::operation_checkpoint(control);
        if (!original) {
            return settings_failure("NULL_DRAFT", "A repair proposal requires an inspected draft.");
        }
        if (options.algorithm != RepairAlgorithm::packing_envelope &&
            (!std::isfinite(options.tolerance_mm) || options.tolerance_mm <= 0.0)) {
            return settings_failure("INVALID_WELD_TOLERANCE", "Weld tolerance must be finite and positive.");
        }
        if (original->storage_->repair_candidate) {
            return ImportFailure { "INVALID_SOLID", "REPAIR_PROVENANCE_REQUIRED",
                                   "Create another repair proposal from the original inspected draft.", std::nullopt };
        }

        const auto admission = estimate_repair_admission(*original, options, control);
        if (const auto* failure = std::get_if<ImportFailure>(&admission)) {
            return *failure;
        }
        const auto allowance = std::min(original->storage_->limits.max_working_bytes, options.max_working_bytes);
        if (std::get<ImportAdmission>(admission).working_bytes_upper_bound > allowance) {
            return resource_failure("WELD_WORKING_BYTES",
                                    "Native repair exceeds its admitted working-memory allowance.");
        }

        const auto mesh = original->mesh();
        auto candidate_storage = std::make_shared<AssetDraft::Storage>();
        candidate_storage->frame = original->storage_->frame;
        candidate_storage->role = original->storage_->role;
        candidate_storage->limits = original->storage_->limits;
        candidate_storage->limits.max_working_bytes = allowance;
        CleanupCounts cleanup = original->report().cleanup;
        std::uint64_t zero_area_faces = original->report().zero_area_faces;
        std::uint64_t duplicate_faces = original->report().duplicate_faces;
        exact::WorkBudget predicate_budget(original->storage_->limits.max_predicate_work, control);
        double max_displacement = 0.0;
        if (options.algorithm == RepairAlgorithm::packing_envelope) {
            control.progress("Wrapping the packing envelope");
            auto enclosed = detail::build_packing_envelope(mesh, *original->report().mesh_bounds_mm, control);
            if (const auto* failure = std::get_if<ImportFailure>(&enclosed)) {
                return *failure;
            }
            auto output = std::get<detail::ReconstructedMesh>(std::move(enclosed));
            candidate_storage->vertices = std::move(output.vertices);
            candidate_storage->triangles = std::move(output.triangles);
        }
        else if (options.algorithm == RepairAlgorithm::manifold_reconstruct) {
            if (original->report().boundary_edges != 0) {
                return ImportFailure { "INVALID_SOLID",
                                       "REPAIR_OPEN_SURFACE",
                                       "Volumetric reconstruction requires closed boundaries. Weld seams first or "
                                       "repair missing faces externally.",
                                       {} };
            }
            control.progress("Reconstructing the surface");
            auto reconstructed = detail::reconstruct_closed_surface(mesh, *original->report().mesh_bounds_mm,
                                                                    options.tolerance_mm, control);
            if (const auto* failure = std::get_if<ImportFailure>(&reconstructed)) {
                return *failure;
            }
            auto output = std::get<detail::ReconstructedMesh>(std::move(reconstructed));
            candidate_storage->vertices = std::move(output.vertices);
            candidate_storage->triangles = std::move(output.triangles);
            detail::operation_checkpoint(control);
        }
        else {
            control.progress("Welding vertices");
            std::vector<std::uint32_t> representatives;
            representatives.reserve(mesh.vertices.size());
            std::vector<std::uint32_t> selected(mesh.vertices.size());
            using Cell = std::array<std::int64_t, 3>;
            std::map<Cell, std::vector<std::uint32_t>> spatial;
            const auto cell_for = [&](const Vec3& point) -> std::optional<Cell> {
                Cell cell {};
                for (unsigned axis = 0; axis < 3; ++axis) {
                    const double coordinate = std::floor(point[axis] / options.tolerance_mm);
                    if (!std::isfinite(coordinate) || std::abs(coordinate) > 0x1p50) {
                        return {};
                    }
                    cell[axis] = static_cast<std::int64_t>(coordinate);
                }
                return cell;
            };
            std::uint64_t candidate_pairs = 0;
            for (std::uint32_t vertex = 0; vertex != mesh.vertices.size(); ++vertex) {
                detail::operation_checkpoint(control);
                selected[vertex] = vertex;
                const auto cell = cell_for(mesh.vertices[vertex]);
                if (!cell) {
                    return settings_failure("WELD_CELL_RANGE", "Weld tolerance is too small for the coordinate range.");
                }
                std::vector<std::uint32_t> nearby_representatives;
                // Two cells cover quotient rounding at the admitted magnitude.
                for (int dz = -2; dz <= 2; ++dz) {
                    for (int dy = -2; dy <= 2; ++dy) {
                        for (int dx = -2; dx <= 2; ++dx) {
                            const auto found = spatial.find(Cell { (*cell)[0] + dx, (*cell)[1] + dy, (*cell)[2] + dz });
                            if (found == spatial.end()) {
                                continue;
                            }
                            for (auto representative : found->second) {
                                detail::operation_checkpoint(control);
                                if (candidate_pairs++ >= options.max_candidate_pairs) {
                                    return resource_failure("WELD_CANDIDATE_PAIRS",
                                                            "Welding exceeds its candidate-pair limit.");
                                }
                                nearby_representatives.push_back(representative);
                            }
                        }
                    }
                }
                // Preserve schema-1 weld replay: choose and test representatives in
                // original vertex order, including the exact-predicate work history.
                std::sort(nearby_representatives.begin(), nearby_representatives.end());
                for (const auto representative : nearby_representatives) {
                    bool nearby = true;
                    for (std::size_t axis = 0; axis != 3; ++axis) {
                        nearby = nearby && std::abs(mesh.vertices[vertex][axis] -
                                                    mesh.vertices[representative][axis]) <= options.tolerance_mm;
                    }
                    if (!nearby) {
                        continue;
                    }
                    const auto comparison = exact::compare_squared_distance(
                        mesh.vertices[vertex], mesh.vertices[representative], options.tolerance_mm, predicate_budget);
                    if (comparison == exact::Comparison::uncertain) {
                        detail::operation_checkpoint(control);
                        return resource_failure("PREDICATE_WORK", "Welding exhausted its exact predicate-work limit.");
                    }
                    if (comparison == exact::Comparison::less || comparison == exact::Comparison::equal) {
                        selected[vertex] = representative;
                        break;
                    }
                }
                if (selected[vertex] == vertex) {
                    representatives.push_back(vertex);
                    spatial[*cell].push_back(vertex);
                }
                else {
                    const auto& representative = mesh.vertices[selected[vertex]];
                    max_displacement =
                        std::max(max_displacement, std::hypot(mesh.vertices[vertex][0] - representative[0],
                                                              mesh.vertices[vertex][1] - representative[1],
                                                              mesh.vertices[vertex][2] - representative[2]));
                }
            }

            candidate_storage->vertices.reserve(representatives.size());
            candidate_storage->triangles.reserve(mesh.triangles.size());
            std::unordered_map<std::uint32_t, std::uint32_t> compact;
            for (const auto representative : representatives) {
                detail::operation_checkpoint(control);
                compact.emplace(representative, static_cast<std::uint32_t>(candidate_storage->vertices.size()));
                candidate_storage->vertices.push_back(mesh.vertices[representative]);
            }

            std::map<Triangle, bool> seen;
            for (const auto& source_face : mesh.triangles) {
                detail::operation_checkpoint(control);
                Triangle face { compact.at(selected[source_face[0]]), compact.at(selected[source_face[1]]),
                                compact.at(selected[source_face[2]]) };
                auto zero = collinear(candidate_storage->vertices[face[0]], candidate_storage->vertices[face[1]],
                                      candidate_storage->vertices[face[2]], predicate_budget);
                if (std::holds_alternative<ImportFailure>(zero)) {
                    detail::operation_checkpoint(control);
                    return std::get<ImportFailure>(std::move(zero));
                }
                if (std::get<bool>(zero)) {
                    ++zero_area_faces;
                    ++cleanup.zero_area_faces_removed;
                    continue;
                }
                if (!seen.emplace(cyclic_key(face), true).second) {
                    ++duplicate_faces;
                    ++cleanup.duplicate_faces_removed;
                    continue;
                }
                candidate_storage->triangles.push_back(face);
            }

            // Match the import admission phase boundary: retain the original owner,
            // release repair indexing payload before topology/BVH scratch grows.
            decltype(representatives) {}.swap(representatives);
            decltype(selected) {}.swap(selected);
            decltype(compact) {}.swap(compact);
            decltype(seen) {}.swap(seen);
            decltype(spatial) {}.swap(spatial);
        }
        control.progress("Checking the candidate solid");
        auto analysis = detail::analyze_solid({ candidate_storage->vertices, candidate_storage->triangles },
                                              candidate_storage->limits, predicate_budget);
        detail::operation_checkpoint(control);
        candidate_storage->report = std::move(analysis.report);
        candidate_storage->report.encoding = original->report().encoding;
        candidate_storage->report.source_byte_size = original->report().source_byte_size;
        candidate_storage->report.source_triangle_count = original->report().source_triangle_count;
        candidate_storage->report.cleanup = cleanup;
        candidate_storage->report.zero_area_faces = zero_area_faces;
        candidate_storage->report.duplicate_faces = duplicate_faces;
        if (candidate_storage->report.validity == Validity::valid) {
            for (std::size_t face = 0; face != candidate_storage->triangles.size(); ++face) {
                if (analysis.flip_faces[face] != 0) {
                    std::swap(candidate_storage->triangles[face][1], candidate_storage->triangles[face][2]);
                    ++candidate_storage->report.cleanup.faces_reoriented;
                }
            }
        }
        candidate_storage->repair_candidate = true;
        if (options.algorithm == RepairAlgorithm::packing_envelope &&
            candidate_storage->report.validity == Validity::valid) {
            const bool cavity = std::ranges::any_of(candidate_storage->report.shells, [](const auto& shell) {
                return !shell.depth || *shell.depth % 2 != 0;
            });
            control.progress("Checking that the envelope encloses the model");
            const auto enclosing = cavity ? Validity::invalid
                                          : detail::certify_surface_enclosure(
                                                { candidate_storage->vertices, candidate_storage->triangles }, mesh,
                                                candidate_storage->limits, control);
            if (enclosing != Validity::valid) {
                candidate_storage->report.validity = enclosing;
                candidate_storage->report.issues.push_back(
                    { "ENVELOPE_ENCLOSURE",
                      "Independent enclosure validation did not certify every source triangle.",
                      {},
                      {},
                      {} });
            }
        }

        auto candidate = std::shared_ptr<const AssetDraft>(new AssetDraft(std::move(candidate_storage)));
        auto proposal_storage = std::make_shared<RepairProposal::Storage>();
        proposal_storage->original = std::move(original);
        proposal_storage->candidate = std::move(candidate);
        proposal_storage->tolerance_mm = options.tolerance_mm;
        proposal_storage->algorithm = options.algorithm;
        proposal_storage->max_displacement_mm = max_displacement;
        detail::operation_checkpoint(control);
        return std::shared_ptr<const RepairProposal>(new RepairProposal(std::move(proposal_storage)));
    }
    catch (const detail::OperationInterrupted& interrupted) {
        const auto code = detail::interruption_code(interrupted.cause);
        return ImportFailure { code, code, "Native repair preparation was interrupted.", {} };
    }
}

ImportOutcome<AcceptedSolid> accept_asset(std::shared_ptr<const AssetDraft> draft) {
  if (!draft) {
    return settings_failure("NULL_DRAFT", "Acceptance requires an inspected draft.");
  }
  if (draft->storage_->repair_candidate) {
    return ImportFailure{
        "INVALID_SOLID", "REPAIR_PROVENANCE_REQUIRED",
        "A repair candidate can only be promoted through its proposal.", std::nullopt};
  }
  const auto& report = draft->report();
  if (report.validity != Validity::valid ||
      report.topology_check != CheckState::complete ||
      report.intersection_check != CheckState::complete ||
      report.containment_check != CheckState::complete ||
      !report.mesh_bounds_mm || !report.volume_mm3) {
    return ImportFailure{
        "INVALID_SOLID", "SOLID_NOT_VALID",
        "Only a completely validated solid can be accepted.", std::nullopt};
  }
  auto storage = std::make_shared<AcceptedSolid::Storage>();
  storage->accepted = std::move(draft);
  return std::shared_ptr<const AcceptedSolid>(new AcceptedSolid(std::move(storage)));
}

ImportOutcome<AcceptedSolid> accept_repair(
    std::shared_ptr<const RepairProposal> proposal) {
  if (!proposal || !proposal->original() || !proposal->candidate()) {
    return settings_failure("NULL_PROPOSAL", "Repair acceptance requires a complete proposal.");
  }
  const auto& report = proposal->candidate()->report();
  if (report.validity != Validity::valid ||
      report.topology_check != CheckState::complete ||
      report.intersection_check != CheckState::complete ||
      report.containment_check != CheckState::complete ||
      !report.mesh_bounds_mm || !report.volume_mm3) {
    return ImportFailure{
        "INVALID_SOLID", "SOLID_NOT_VALID",
        "Only a completely validated repair candidate can be accepted.", std::nullopt};
  }
  auto storage = std::make_shared<AcceptedSolid::Storage>();
  storage->accepted = proposal->candidate();
  storage->repair = std::move(proposal);
  return std::shared_ptr<const AcceptedSolid>(new AcceptedSolid(std::move(storage)));
}

}  // namespace spectrapack::geometry
