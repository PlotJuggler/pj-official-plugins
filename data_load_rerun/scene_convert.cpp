// SPDX-License-Identifier: MIT
#include "scene_convert.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>

#include "object_convert.hpp"
#include "transform_math.hpp"

namespace pj_rerun {
namespace {

using PJ::sdk::ColorRGBA;
using PJ::sdk::Point3;
using PJ::sdk::Vector3;

constexpr ColorRGBA kDefaultColor{200, 200, 200, 255};
/// rerun.components.FillMode
constexpr uint8_t kSolid = 3;
/// Rerun's default line width, in screen pixels.
constexpr double kDefaultLineWidth = 1.5;
/// Few bytes of poses can repeat a large mesh any number of times. No copy starts beyond this size, which is also what
/// PlotJuggler accepts at most in one object.
constexpr size_t kMaxBytes = size_t{512} << 20U;

enum class ValueType { kFloat, kVec3, kVec4, kMat3, kIndices, kStrip, kAxisAngle, kU8, kU16, kU32, kBlob, kText };

struct SceneComponent {
  std::string_view name;
  ValueType type;
  SceneRole role = SceneRole::kSecondary;
};

constexpr SceneComponent kComponents[] = {
    {"Boxes3D:half_sizes", ValueType::kVec3, SceneRole::kPrimary},
    {"Boxes3D:centers", ValueType::kVec3},
    {"Boxes3D:quaternions", ValueType::kVec4},
    {"Boxes3D:rotation_axis_angles", ValueType::kAxisAngle},
    {"Boxes3D:colors", ValueType::kU32},
    {"Boxes3D:fill_mode", ValueType::kU8},
    {"Boxes3D:class_ids", ValueType::kU16},
    {"Ellipsoids3D:half_sizes", ValueType::kVec3, SceneRole::kPrimary},
    {"Ellipsoids3D:centers", ValueType::kVec3},
    {"Ellipsoids3D:quaternions", ValueType::kVec4},
    {"Ellipsoids3D:rotation_axis_angles", ValueType::kAxisAngle},
    {"Ellipsoids3D:colors", ValueType::kU32},
    {"Ellipsoids3D:class_ids", ValueType::kU16},
    {"Cylinders3D:lengths", ValueType::kFloat, SceneRole::kPrimary},
    {"Cylinders3D:radii", ValueType::kFloat},
    {"Cylinders3D:centers", ValueType::kVec3},
    {"Cylinders3D:quaternions", ValueType::kVec4},
    {"Cylinders3D:rotation_axis_angles", ValueType::kAxisAngle},
    {"Cylinders3D:colors", ValueType::kU32},
    {"Cylinders3D:class_ids", ValueType::kU16},
    {"Capsules3D:lengths", ValueType::kFloat, SceneRole::kPrimary},
    {"Capsules3D:radii", ValueType::kFloat},
    {"Capsules3D:translations", ValueType::kVec3},
    {"Capsules3D:quaternions", ValueType::kVec4},
    {"Capsules3D:rotation_axis_angles", ValueType::kAxisAngle},
    {"Capsules3D:colors", ValueType::kU32},
    {"Capsules3D:class_ids", ValueType::kU16},
    {"Arrows3D:vectors", ValueType::kVec3, SceneRole::kPrimary},
    {"Arrows3D:origins", ValueType::kVec3},
    {"Arrows3D:radii", ValueType::kFloat},
    {"Arrows3D:colors", ValueType::kU32},
    {"Arrows3D:class_ids", ValueType::kU16},
    {"LineStrips3D:strips", ValueType::kStrip, SceneRole::kPrimary},
    {"LineStrips3D:radii", ValueType::kFloat},
    {"LineStrips3D:colors", ValueType::kU32},
    {"LineStrips3D:class_ids", ValueType::kU16},
    {"Mesh3D:vertex_positions", ValueType::kVec3, SceneRole::kPrimary},
    {"Mesh3D:triangle_indices", ValueType::kIndices},
    {"Mesh3D:vertex_colors", ValueType::kU32},
    {"Mesh3D:albedo_factor", ValueType::kU32},
    {"Asset3D:blob", ValueType::kBlob, SceneRole::kPrimary},
    {"Asset3D:media_type", ValueType::kText},
    {"Asset3D:albedo_factor", ValueType::kU32},
    {"InstancePoses3D:translations", ValueType::kVec3, SceneRole::kPose},
    {"InstancePoses3D:quaternions", ValueType::kVec4, SceneRole::kPose},
    {"InstancePoses3D:rotation_axis_angles", ValueType::kAxisAngle, SceneRole::kPose},
    {"InstancePoses3D:scales", ValueType::kVec3, SceneRole::kPose},
    {"InstancePoses3D:mat3x3", ValueType::kMat3, SceneRole::kPose},
};

const SceneComponent* findComponent(std::string_view name) {
  const auto* it =
      std::find_if(std::begin(kComponents), std::end(kComponents), [&](const auto& c) { return c.name == name; });
  return it == std::end(kComponents) ? nullptr : it;
}

bool isArrayOf(const arrow::DataType& type, int32_t size, arrow::Type::type item) {
  if (type.id() != arrow::Type::FIXED_SIZE_LIST) {
    return false;
  }
  const auto& list = static_cast<const arrow::FixedSizeListType&>(type);
  return list.list_size() == size && list.value_type()->id() == item;
}

bool matches(ValueType expected, const arrow::DataType& type) {
  switch (expected) {
    case ValueType::kFloat:
      return type.id() == arrow::Type::FLOAT;
    case ValueType::kVec3:
      return isArrayOf(type, 3, arrow::Type::FLOAT);
    case ValueType::kVec4:
      return isArrayOf(type, 4, arrow::Type::FLOAT);
    case ValueType::kMat3:
      return isArrayOf(type, 9, arrow::Type::FLOAT);
    case ValueType::kIndices:
      return isArrayOf(type, 3, arrow::Type::UINT32);
    case ValueType::kStrip:
      return type.id() == arrow::Type::LIST &&
             isArrayOf(*static_cast<const arrow::ListType&>(type).value_type(), 3, arrow::Type::FLOAT);
    case ValueType::kAxisAngle: {
      if (type.id() != arrow::Type::STRUCT) {
        return false;
      }
      const auto& record = static_cast<const arrow::StructType&>(type);
      const auto axis = record.GetFieldByName("axis");
      const auto angle = record.GetFieldByName("angle");
      return axis && angle && isArrayOf(*axis->type(), 3, arrow::Type::FLOAT) &&
             angle->type()->id() == arrow::Type::FLOAT;
    }
    case ValueType::kU8:
      return type.id() == arrow::Type::UINT8;
    case ValueType::kU16:
      return type.id() == arrow::Type::UINT16;
    case ValueType::kU32:
      return type.id() == arrow::Type::UINT32;
    case ValueType::kBlob:
      return type.id() == arrow::Type::LIST || type.id() == arrow::Type::LARGE_LIST ||
             type.id() == arrow::Type::BINARY || type.id() == arrow::Type::LARGE_BINARY;
    case ValueType::kText:
      return type.id() == arrow::Type::STRING;
  }
  return false;
}

/// `count` values of N numbers each, inside an Arrow array.
template <typename ArrowType, size_t N>
struct Values {
  using Number = typename ArrowType::c_type;
  const Number* data = nullptr;
  int64_t count = 0;

  /// The value of an instance. Past the end the last one repeats, as in Rerun; nullptr when there is none.
  [[nodiscard]] const Number* at(int64_t instance) const {
    return count == 0 ? nullptr : data + std::min(instance, count - 1) * static_cast<int64_t>(N);
  }
  [[nodiscard]] std::optional<std::array<double, N>> numbers(int64_t instance) const {
    const Number* value = at(instance);
    if (value == nullptr) {
      return std::nullopt;
    }
    std::array<double, N> out{};
    std::copy_n(value, N, out.begin());
    return out;
  }
  [[nodiscard]] std::optional<Vector3> vector(int64_t instance) const {
    const Number* v = at(instance);
    return v == nullptr ? std::nullopt : std::optional(Vector3{v[0], v[1], v[2]});
  }
};

/// `count` values from position `first` of an array; none when its type is another.
template <typename ArrowType, size_t N>
Values<ArrowType, N> valuesOf(const arrow::Array* array, int64_t first, int64_t count) {
  if (array == nullptr || count <= 0) {
    return {};
  }
  if constexpr (N > 1) {
    if (!isArrayOf(*array->type(), static_cast<int32_t>(N), ArrowType::type_id)) {
      return {};
    }
    const auto& lists = static_cast<const arrow::FixedSizeListArray&>(*array);
    first = (first + lists.offset()) * static_cast<int64_t>(N);
    array = lists.values().get();
  }
  if (array->type_id() != ArrowType::type_id) {
    return {};
  }
  return {static_cast<const arrow::NumericArray<ArrowType>&>(*array).raw_values() + first, count};
}

using Floats = Values<arrow::FloatType, 1>;
using Vec3s = Values<arrow::FloatType, 3>;
using Vec4s = Values<arrow::FloatType, 4>;

/// The instances of one component in one row of the file.
struct Instances {
  const arrow::Array* array = nullptr;
  int64_t first = 0;
  int64_t count = 0;
};

Instances instancesOf(const ComponentRow& at) {
  const int64_t count = at.column == nullptr ? 0 : at.column->count(at.row);
  return count == 0 ? Instances{}
                    : Instances{at.column->data->values().get(), at.column->data->value_offset(at.row), count};
}

/// The components of one archetype.
class Archetype {
 public:
  Archetype(const ComponentRows& rows, std::string_view name) : rows_(rows), prefix_(std::string(name) + ":") {}

  [[nodiscard]] ComponentRow row(std::string_view field) const {
    const auto it = rows_.find(prefix_ + std::string(field));
    return it == rows_.end() ? ComponentRow{} : it->second;
  }
  [[nodiscard]] Instances instances(std::string_view field) const {
    return instancesOf(row(field));
  }
  template <typename ArrowType, size_t N = 1>
  [[nodiscard]] Values<ArrowType, N> values(std::string_view field) const {
    const Instances found = instances(field);
    return valuesOf<ArrowType, N>(found.array, found.first, found.count);
  }

 private:
  const ComponentRows& rows_;
  std::string prefix_;
};

/// The transforms given by the components of an archetype, one per instance.
class Transforms {
 public:
  Transforms(const Archetype& from, std::string_view translations)
      : translations_(from.values<arrow::FloatType, 3>(translations)),
        quaternions_(from.values<arrow::FloatType, 4>("quaternions")),
        scales_(from.values<arrow::FloatType, 3>("scales")),
        matrices_(from.values<arrow::FloatType, 9>("mat3x3")) {
    const Instances rotations = from.instances("rotation_axis_angles");
    if (rotations.array != nullptr && matches(ValueType::kAxisAngle, *rotations.array->type())) {
      const auto& record = static_cast<const arrow::StructArray&>(*rotations.array);
      axes_ = valuesOf<arrow::FloatType, 3>(record.GetFieldByName("axis").get(), rotations.first, rotations.count);
      angles_ = valuesOf<arrow::FloatType, 1>(record.GetFieldByName("angle").get(), rotations.first, rotations.count);
    }
  }

  [[nodiscard]] int64_t count() const {
    return std::max({translations_.count, quaternions_.count, axes_.count, scales_.count, matrices_.count});
  }

  /// nullopt when its rotation is invalid.
  [[nodiscard]] std::optional<Affine> at(int64_t instance) const {
    std::optional<std::array<double, 4>> axis_angle;
    if (const float* axis = axes_.at(instance)) {
      axis_angle = {axis[0], axis[1], axis[2], *angles_.at(instance)};
    }
    const auto linear = composeLinear(
        axis_angle, quaternions_.numbers(instance), scales_.numbers(instance), matrices_.numbers(instance));
    if (!linear) {
      return std::nullopt;
    }
    return Affine{*linear, translations_.vector(instance).value_or(Vector3{})};
  }

 private:
  Vec3s translations_;
  Vec4s quaternions_;
  Vec3s axes_;
  Floats angles_;
  Vec3s scales_;
  Values<arrow::FloatType, 9> matrices_;
};

/// Rerun stores 0xRRGGBBAA.
ColorRGBA toColor(uint32_t rgba) {
  return {
      static_cast<uint8_t>(rgba >> 24U), static_cast<uint8_t>(rgba >> 16U), static_cast<uint8_t>(rgba >> 8U),
      static_cast<uint8_t>(rgba)};
}

class Colors {
 public:
  Colors(const Archetype& from, const ClassTable& classes)
      : colors_(from.values<arrow::UInt32Type>("colors")),
        class_ids_(from.values<arrow::UInt16Type>("class_ids")),
        classes_(classes) {}

  [[nodiscard]] ColorRGBA at(int64_t instance) const {
    if (const uint32_t* color = colors_.at(instance)) {
      return toColor(*color);
    }
    if (const uint16_t* id = class_ids_.at(instance)) {
      if (const auto it = classes_.find(*id); it != classes_.end() && it->second.color) {
        return *it->second.color;
      }
    }
    return kDefaultColor;
  }

 private:
  Values<arrow::UInt32Type, 1> colors_;
  Values<arrow::UInt16Type, 1> class_ids_;
  const ClassTable& classes_;
};

Point3 toPoint(const Vector3& v) {
  return {v.x, v.y, v.z};
}

double lengthOf(const Vector3& v) {
  return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

/// The rotation that takes +x to the direction of `v`.
std::optional<PJ::sdk::Quaternion> rotationFromX(const Vector3& v) {
  const double length = lengthOf(v);
  if (!std::isfinite(length) || length < 1e-12) {
    return std::nullopt;
  }
  if (v.x / length < -1 + 1e-9) {
    return PJ::sdk::Quaternion{0, 0, 1, 0};  // opposite: any half turn across x does
  }
  return normalized({0, -v.z / length, v.y / length, 1 + v.x / length});
}

/// Positive radii are in scene units, negative ones in screen pixels.
void setThickness(PJ::sdk::LinePrimitive& line, const float* radius) {
  line.scale_invariant = radius == nullptr || *radius < 0;
  line.thickness = radius == nullptr ? kDefaultLineWidth : 2 * std::abs(static_cast<double>(*radius));
}

std::string sniffModelType(PJ::Span<const uint8_t> bytes) {
  const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  const auto startsWith = [&](std::string_view prefix) { return text.substr(0, prefix.size()) == prefix; };
  if (startsWith("glTF")) {
    return "model/gltf-binary";
  }
  constexpr size_t kStlHeader = 84;  // 80 bytes of any text, then the number of 50-byte triangles
  if (bytes.size() >= kStlHeader) {
    uint32_t triangles = 0;
    std::memcpy(&triangles, bytes.data() + 80, sizeof(triangles));
    if (bytes.size() == kStlHeader + uint64_t{50} * triangles) {
      return "model/stl";
    }
  }
  if (startsWith("solid")) {
    return "model/stl";
  }
  if (startsWith("v ") || startsWith("o ") || startsWith("g ") || startsWith("#") || startsWith("mtllib")) {
    return "model/obj";
  }
  return {};
}

/// Converts the archetypes of one entity.
class SceneBuilder {
 public:
  SceneBuilder(const ComponentRows& rows, const ClassTable& classes, PJ::sdk::SceneEntity& out)
      : rows_(rows), classes_(classes), poses_(Archetype(rows, "InstancePoses3D"), "translations"), out_(out) {}

  void addAll() {
    addBoxes();
    addEllipsoids();
    addCylinders();
    addCapsules();
    addArrows();
    addLineStrips();
    addMesh();
    addAsset();
  }

 private:
  [[nodiscard]] int64_t poseCount() const {
    return std::max<int64_t>(poses_.count(), 1);
  }

  /// Whether another `bytes` may be written.
  bool spend(size_t bytes) {
    const bool within = spent_ < kMaxBytes;
    spent_ += bytes;
    return within;
  }

  /// Calls draw(shape, transform, color) for each solid. Rerun pairs shapes with instance poses, and repeats the last
  /// of the shorter list.
  template <typename Draw>
  void forEachSolid(const Archetype& from, std::string_view centers, int64_t shapes, Draw&& draw) {
    if (shapes == 0) {
      return;
    }
    const Transforms own(from, centers);
    const Colors colors(from, classes_);
    for (int64_t i = 0; i < std::max(shapes, poseCount()); ++i) {
      const int64_t shape = std::min(i, shapes - 1);
      const auto pose = poses_.at(i);
      const auto local = own.at(shape);
      if (pose && local) {
        draw(shape, multiply(*pose, *local), colors.at(i));
      }
    }
  }

  void addBoxes() {
    const Archetype boxes(rows_, "Boxes3D");
    const auto half_sizes = boxes.values<arrow::FloatType, 3>("half_sizes");
    const uint8_t* fill = boxes.values<arrow::UInt8Type>("fill_mode").at(0);
    if (fill != nullptr && *fill == kSolid) {
      forEachSolid(boxes, "centers", half_sizes.count, [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
        addSolid(out_.cubes, at, *half_sizes.vector(shape), color);
      });
      return;
    }
    PJ::sdk::LinePrimitive edges;
    edges.type = PJ::sdk::LineType::kLineList;
    setThickness(edges, nullptr);
    forEachSolid(boxes, "centers", half_sizes.count, [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
      const Vector3 half = *half_sizes.vector(shape);
      const auto first = static_cast<uint32_t>(edges.points.size());
      // Bit k of a corner is its side along axis k: an edge joins two corners that differ in one bit.
      for (uint32_t corner = 0; corner < 8; ++corner) {
        const Vector3 local{
            (corner & 1U) != 0 ? half.x : -half.x, (corner & 2U) != 0 ? half.y : -half.y,
            (corner & 4U) != 0 ? half.z : -half.z};
        edges.points.push_back(toPoint(apply(at, local)));
        edges.colors.push_back(color);
        for (uint32_t axis = 1; axis < 8; axis <<= 1U) {
          if ((corner & axis) == 0) {
            edges.indices.push_back(first + corner);
            edges.indices.push_back(first + corner + axis);
          }
        }
      }
    });
    if (!edges.points.empty()) {
      edges.color = edges.colors.front();
      out_.lines.push_back(std::move(edges));
    }
  }

  void addEllipsoids() {
    const Archetype ellipsoids(rows_, "Ellipsoids3D");
    const auto half_sizes = ellipsoids.values<arrow::FloatType, 3>("half_sizes");
    forEachSolid(ellipsoids, "centers", half_sizes.count, [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
      addSolid(out_.spheres, at, *half_sizes.vector(shape), color);
    });
  }

  void addCylinders() {
    const Archetype cylinders(rows_, "Cylinders3D");
    const auto lengths = cylinders.values<arrow::FloatType>("lengths");
    const auto radii = cylinders.values<arrow::FloatType>("radii");
    if (radii.count == 0) {
      return;
    }
    forEachSolid(cylinders, "centers", lengths.count, [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
      const double radius = *radii.at(shape);
      addSolid(out_.cylinders, at, {radius, radius, *lengths.at(shape) / 2.0}, color);
    });
  }

  /// A capsule goes from its translation, the center of one cap, along +z to the center of the other.
  void addCapsules() {
    const Archetype capsules(rows_, "Capsules3D");
    const auto lengths = capsules.values<arrow::FloatType>("lengths");
    const auto radii = capsules.values<arrow::FloatType>("radii");
    if (radii.count == 0) {
      return;
    }
    forEachSolid(capsules, "translations", lengths.count, [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
      const double radius = *radii.at(shape);
      const double length = *lengths.at(shape);
      const auto alongZ = [&](double z) { return multiply(at, Affine{kIdentity3, {0, 0, z}}); };
      addSolid(out_.cylinders, alongZ(length / 2), {radius, radius, length / 2}, color);
      addSolid(out_.spheres, alongZ(0), {radius, radius, radius}, color);
      addSolid(out_.spheres, alongZ(length), {radius, radius, radius}, color);
    });
  }

  template <typename Primitive>
  static void addSolid(
      std::vector<Primitive>& out, const Affine& at, const Vector3& half_size, const ColorRGBA& color) {
    const auto parts = decompose(at.linear);
    if (!parts) {
      return;
    }
    Primitive solid;
    solid.pose = {at.translation, toQuaternion(parts->rotation)};
    // The solids are symmetric: mirroring does not change them.
    solid.size = {
        2 * std::abs(half_size.x * parts->scale.x), 2 * std::abs(half_size.y * parts->scale.y),
        2 * std::abs(half_size.z * parts->scale.z)};
    solid.color = color;
    out.push_back(std::move(solid));
  }

  // Rerun applies only the first instance pose to arrows and line strips.

  void addArrows() {
    const Archetype arrows(rows_, "Arrows3D");
    const auto vectors = arrows.values<arrow::FloatType, 3>("vectors");
    const auto origins = arrows.values<arrow::FloatType, 3>("origins");
    const auto radii = arrows.values<arrow::FloatType>("radii");
    const Colors colors(arrows, classes_);
    const auto pose = poses_.at(0);
    for (int64_t i = 0; pose && i < vectors.count; ++i) {
      const Vector3 logged = *vectors.vector(i);
      const Vector3 vector = multiply(pose->linear, logged);
      const auto rotation = rotationFromX(vector);
      if (!rotation) {
        continue;  // it points nowhere
      }
      const double length = lengthOf(vector);
      const float* radius = radii.at(i);
      PJ::sdk::ArrowPrimitive arrow;
      arrow.pose = {apply(*pose, origins.vector(i).value_or(Vector3{})), *rotation};
      // A width in screen pixels (negative, or the default) has no equivalent here: it follows the length.
      arrow.shaft_diameter =
          radius != nullptr && *radius > 0 ? 2.0 * *radius * (length / lengthOf(logged)) : length * 0.05;
      arrow.head_diameter = 2 * arrow.shaft_diameter;
      arrow.head_length = std::min(2 * arrow.head_diameter, length / 2);
      arrow.shaft_length = length - arrow.head_length;
      arrow.color = colors.at(i);
      out_.arrows.push_back(arrow);
    }
  }

  void addLineStrips() {
    const Archetype lines(rows_, "LineStrips3D");
    const Instances strips = lines.instances("strips");
    if (strips.array == nullptr || !matches(ValueType::kStrip, *strips.array->type())) {
      return;
    }
    const auto& lists = static_cast<const arrow::ListArray&>(*strips.array);
    const auto radii = lines.values<arrow::FloatType>("radii");
    const Colors colors(lines, classes_);
    const auto pose = poses_.at(0);
    for (int64_t i = 0; pose && i < strips.count; ++i) {
      const int64_t at = strips.first + i;
      const auto points =
          valuesOf<arrow::FloatType, 3>(lists.values().get(), lists.value_offset(at), lists.value_length(at));
      PJ::sdk::LinePrimitive line;
      line.type = PJ::sdk::LineType::kLineStrip;
      setThickness(line, radii.at(i));
      line.color = colors.at(i);
      line.points = transformed(points, *pose);
      out_.lines.push_back(std::move(line));
    }
  }

  static std::vector<Point3> transformed(const Vec3s& points, const Affine& by) {
    std::vector<Point3> out;
    out.reserve(static_cast<size_t>(points.count));
    for (int64_t i = 0; i < points.count; ++i) {
      out.push_back(toPoint(apply(by, *points.vector(i))));
    }
    return out;
  }

  void addMesh() {
    const Archetype logged(rows_, "Mesh3D");
    const auto positions = logged.values<arrow::FloatType, 3>("vertex_positions");
    const auto triangles = logged.values<arrow::UInt32Type, 3>("triangle_indices");
    const auto vertex_colors = logged.values<arrow::UInt32Type>("vertex_colors");
    if (positions.count == 0) {
      return;
    }
    PJ::sdk::TrianglePrimitive mesh;
    for (int64_t i = 0; i < triangles.count; ++i) {
      const uint32_t* corners = triangles.at(i);
      if (std::all_of(corners, corners + 3, [&](uint32_t vertex) { return vertex < positions.count; })) {
        mesh.indices.insert(mesh.indices.end(), corners, corners + 3);
      }
    }
    if (triangles.count > 0 && mesh.indices.empty()) {
      return;  // without indices the vertices would be taken for triangles
    }
    if (vertex_colors.count > 0) {
      mesh.colors.reserve(static_cast<size_t>(positions.count));
      for (int64_t i = 0; i < positions.count; ++i) {
        mesh.colors.push_back(toColor(*vertex_colors.at(i)));
      }
    }
    const uint32_t* albedo = logged.values<arrow::UInt32Type>("albedo_factor").at(0);
    mesh.color = albedo == nullptr ? kDefaultColor : toColor(*albedo);

    const size_t bytes = static_cast<size_t>(positions.count) * sizeof(Point3) +
                         mesh.colors.size() * sizeof(ColorRGBA) + mesh.indices.size() * sizeof(uint32_t);
    for (int64_t i = 0; i < poseCount() && spend(bytes); ++i) {
      if (const auto pose = poses_.at(i)) {
        out_.triangles.push_back(mesh);
        out_.triangles.back().points = transformed(positions, *pose);
      }
    }
  }

  void addAsset() {
    const Archetype asset(rows_, "Asset3D");
    const ComponentRow blob = asset.row("blob");
    const auto bytes = readBlob(blob.column, blob.row);
    if (!bytes || bytes->empty()) {
      return;
    }
    const ComponentRow media_type = asset.row("media_type");
    PJ::sdk::ModelPrimitive model;
    model.media_type = readString(media_type.column, media_type.row).value_or("");
    if (model.media_type.empty()) {
      model.media_type = sniffModelType(*bytes);
    }
    if (const uint32_t* albedo = asset.values<arrow::UInt32Type>("albedo_factor").at(0)) {
      model.color = toColor(*albedo);
      model.override_color = true;
    }
    for (int64_t i = 0; i < poseCount() && spend(bytes->size()); ++i) {
      const auto pose = poses_.at(i);
      const auto parts = pose ? decompose(pose->linear) : std::nullopt;
      if (parts) {
        out_.models.push_back(model);
        auto& placed = out_.models.back();
        placed.pose = {pose->translation, toQuaternion(parts->rotation)};
        placed.scale = parts->scale;
        placed.data.assign(bytes->begin(), bytes->end());
      }
    }
  }

  const ComponentRows& rows_;
  const ClassTable& classes_;
  Transforms poses_;
  PJ::sdk::SceneEntity& out_;
  size_t spent_ = 0;
};

}  // namespace

ClassTable readAnnotationContext(const ComponentColumn* column, int64_t row) {
  const Instances context = instancesOf({column, row});
  if (context.array == nullptr || context.array->type_id() != arrow::Type::LIST ||
      context.array->IsNull(context.first)) {
    return {};
  }
  const auto& lists = static_cast<const arrow::ListArray&>(*context.array);
  // list<struct<class_id, class_description: struct<info: struct<id, label, color>, ...>>>
  const auto field = [](const arrow::Array* array, const char* name, arrow::Type::type type) {
    std::shared_ptr<arrow::Array> found;
    if (array != nullptr && array->type_id() == arrow::Type::STRUCT) {
      found = static_cast<const arrow::StructArray&>(*array).GetFieldByName(name);
    }
    return found != nullptr && found->type_id() == type ? found : nullptr;
  };
  const auto ids = field(lists.values().get(), "class_id", arrow::Type::UINT16);
  const auto description = field(lists.values().get(), "class_description", arrow::Type::STRUCT);
  const auto info = field(description.get(), "info", arrow::Type::STRUCT);
  const auto labels = field(info.get(), "label", arrow::Type::STRING);
  const auto colors = field(info.get(), "color", arrow::Type::UINT32);
  if (ids == nullptr) {
    return {};
  }
  ClassTable classes;
  const int64_t first = lists.value_offset(context.first);
  for (int64_t i = first; i < first + lists.value_length(context.first); ++i) {
    ClassInfo& entry = classes[static_cast<const arrow::UInt16Array&>(*ids).Value(i)];
    if (labels != nullptr && !labels->IsNull(i)) {
      entry.label = static_cast<const arrow::StringArray&>(*labels).GetString(i);
    }
    if (colors != nullptr && !colors->IsNull(i)) {
      entry.color = toColor(static_cast<const arrow::UInt32Array&>(*colors).Value(i));
    }
  }
  return classes;
}

bool isSceneArchetype(std::string_view component) {
  const std::string_view prefix = component.substr(0, component.find(':') + 1);
  return !prefix.empty() && std::any_of(std::begin(kComponents), std::end(kComponents), [&](const auto& c) {
    return c.name.substr(0, prefix.size()) == prefix;
  });
}

SceneRole sceneRole(std::string_view component) {
  const SceneComponent* known = findComponent(component);
  return known == nullptr ? SceneRole::kNone : known->role;
}

bool isReadable(const ComponentColumn& column) {
  const SceneComponent* known = findComponent(column.name);
  return known != nullptr && matches(known->type, *column.data->value_type());
}

PJ::sdk::SceneEntities makeSceneEntities(
    const ComponentRows& rows, const ClassTable& classes, std::string id, std::string frame) {
  PJ::sdk::SceneEntities scene;
  auto& entity = scene.entities.emplace_back();
  entity.id = std::move(id);
  entity.frame_id = std::move(frame);
  // Unstamped and locked to its frame: PlotJuggler places it with the transforms at the cursor, as Rerun does.
  entity.frame_locked = true;
  SceneBuilder(rows, classes, entity).addAll();
  return scene;
}

}  // namespace pj_rerun
