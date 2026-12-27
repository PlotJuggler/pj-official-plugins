// SPDX-License-Identifier: MIT
#include "scene_convert.hpp"

#include <algorithm>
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

/// rerun.components.FillMode
constexpr uint8_t kSolid = 3;
/// Rerun's default line width, in screen pixels.
constexpr double kDefaultLineWidth = 1.5;

constexpr ComponentSpec kComponents[] = {
    {"Boxes3D:half_sizes", ValueType::kVec3, ComponentRole::kPrimary},
    {"Boxes3D:centers", ValueType::kVec3},
    {"Boxes3D:quaternions", ValueType::kVec4},
    {"Boxes3D:rotation_axis_angles", ValueType::kAxisAngle},
    {"Boxes3D:colors", ValueType::kU32},
    {"Boxes3D:fill_mode", ValueType::kU8},
    {"Boxes3D:class_ids", ValueType::kU16},
    {"Ellipsoids3D:half_sizes", ValueType::kVec3, ComponentRole::kPrimary},
    {"Ellipsoids3D:centers", ValueType::kVec3},
    {"Ellipsoids3D:quaternions", ValueType::kVec4},
    {"Ellipsoids3D:rotation_axis_angles", ValueType::kAxisAngle},
    {"Ellipsoids3D:colors", ValueType::kU32},
    {"Ellipsoids3D:class_ids", ValueType::kU16},
    {"Cylinders3D:lengths", ValueType::kFloat, ComponentRole::kPrimary},
    {"Cylinders3D:radii", ValueType::kFloat},
    {"Cylinders3D:centers", ValueType::kVec3},
    {"Cylinders3D:quaternions", ValueType::kVec4},
    {"Cylinders3D:rotation_axis_angles", ValueType::kAxisAngle},
    {"Cylinders3D:colors", ValueType::kU32},
    {"Cylinders3D:class_ids", ValueType::kU16},
    {"Capsules3D:lengths", ValueType::kFloat, ComponentRole::kPrimary},
    {"Capsules3D:radii", ValueType::kFloat},
    {"Capsules3D:translations", ValueType::kVec3},
    {"Capsules3D:quaternions", ValueType::kVec4},
    {"Capsules3D:rotation_axis_angles", ValueType::kAxisAngle},
    {"Capsules3D:colors", ValueType::kU32},
    {"Capsules3D:class_ids", ValueType::kU16},
    {"Arrows3D:vectors", ValueType::kVec3, ComponentRole::kPrimary},
    {"Arrows3D:origins", ValueType::kVec3},
    {"Arrows3D:radii", ValueType::kFloat},
    {"Arrows3D:colors", ValueType::kU32},
    {"Arrows3D:class_ids", ValueType::kU16},
    {"LineStrips3D:strips", ValueType::kStrip3, ComponentRole::kPrimary},
    {"LineStrips3D:radii", ValueType::kFloat},
    {"LineStrips3D:colors", ValueType::kU32},
    {"LineStrips3D:class_ids", ValueType::kU16},
    {"Mesh3D:vertex_positions", ValueType::kVec3, ComponentRole::kPrimary},
    {"Mesh3D:triangle_indices", ValueType::kIndices},
    {"Mesh3D:vertex_colors", ValueType::kU32},
    {"Mesh3D:albedo_factor", ValueType::kU32},
    {"Mesh3D:class_ids", ValueType::kU16},
    {"Asset3D:blob", ValueType::kBlob, ComponentRole::kPrimary},
    {"Asset3D:media_type", ValueType::kText},
    {"Asset3D:albedo_factor", ValueType::kU32},
    {"InstancePoses3D:translations", ValueType::kVec3, ComponentRole::kPose},
    {"InstancePoses3D:quaternions", ValueType::kVec4, ComponentRole::kPose},
    {"InstancePoses3D:rotation_axis_angles", ValueType::kAxisAngle, ComponentRole::kPose},
    {"InstancePoses3D:scales", ValueType::kVec3, ComponentRole::kPose},
    {"InstancePoses3D:mat3x3", ValueType::kMat3, ComponentRole::kPose},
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

bool isGltf(std::string_view media_type) {
  return media_type == "model/gltf-binary" || media_type == "model/gltf+json";
}

/// The media type of an Asset3D; empty when PlotJuggler cannot load it.
std::string modelType(const Archetype& asset, PJ::Span<const uint8_t> bytes) {
  const ComponentRow logged = asset.row("media_type");
  std::string type = readString(logged.column, logged.row).value_or("");
  if (type.empty()) {
    type = sniffModelType(bytes);
  }
  return isGltf(type) || type == "model/stl" || type == "model/obj" ? type : std::string{};
}

/// Converts the archetypes of one entity.
class SceneBuilder {
 public:
  SceneBuilder(const ComponentRows& rows, const ClassTable& classes, size_t& bytes_left, PJ::sdk::SceneEntity& out)
      : rows_(rows),
        classes_(classes),
        poses_(Archetype(rows, "InstancePoses3D"), "translations"),
        out_(out),
        bytes_left_(bytes_left) {}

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
    if (bytes > bytes_left_) {
      return false;
    }
    bytes_left_ -= bytes;
    return true;
  }

  /// Calls draw(shape, transform, color), which writes `bytes`, for each solid. Rerun pairs shapes with instance poses,
  /// and repeats the last of the shorter list.
  template <typename Draw>
  void forEachSolid(const Archetype& from, std::string_view centers, int64_t shapes, size_t bytes, Draw&& draw) {
    if (shapes == 0) {
      return;
    }
    const Transforms own(from, centers);
    const InstanceStyle style(from, classes_);
    for (int64_t i = 0; i < std::max(shapes, poseCount()); ++i) {
      // Also for those that are not drawn: it bounds the work.
      if (!spend(bytes)) {
        return;
      }
      const int64_t shape = std::min(i, shapes - 1);
      const auto pose = poses_.at(i);
      const auto local = own.at(shape);
      if (pose && local) {
        draw(shape, multiply(*pose, *local), style.color(i));
      }
    }
  }

  void addBoxes() {
    const Archetype boxes(rows_, "Boxes3D");
    const auto half_sizes = boxes.values<arrow::FloatType, 3>("half_sizes");
    const uint8_t* fill = boxes.values<arrow::UInt8Type>("fill_mode").at(0);
    if (fill != nullptr && *fill == kSolid) {
      forEachSolid(
          boxes, "centers", half_sizes.count, sizeof(PJ::sdk::CubePrimitive),
          [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
            addSolid(out_.cubes, at, *half_sizes.vector(shape), color);
          });
      return;
    }
    PJ::sdk::LinePrimitive edges;
    edges.type = PJ::sdk::LineType::kLineList;
    setThickness(edges, nullptr);
    constexpr size_t kBoxBytes = 8 * (sizeof(Point3) + sizeof(ColorRGBA)) + 24 * sizeof(uint32_t);
    forEachSolid(
        boxes, "centers", half_sizes.count, kBoxBytes, [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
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
    forEachSolid(
        ellipsoids, "centers", half_sizes.count, sizeof(PJ::sdk::SpherePrimitive),
        [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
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
    forEachSolid(
        cylinders, "centers", lengths.count, sizeof(PJ::sdk::CylinderPrimitive),
        [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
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
    constexpr size_t kCapsuleBytes = sizeof(PJ::sdk::CylinderPrimitive) + 2 * sizeof(PJ::sdk::SpherePrimitive);
    forEachSolid(
        capsules, "translations", lengths.count, kCapsuleBytes,
        [&](int64_t shape, const Affine& at, const ColorRGBA& color) {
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
    const InstanceStyle style(arrows, classes_);
    const auto pose = poses_.at(0);
    for (int64_t i = 0; pose && i < vectors.count; ++i) {
      if (!spend(sizeof(PJ::sdk::ArrowPrimitive))) {
        return;
      }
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
      arrow.color = style.color(i);
      out_.arrows.push_back(arrow);
    }
  }

  void addLineStrips() {
    const Archetype lines(rows_, "LineStrips3D");
    const auto radii = lines.values<arrow::FloatType>("radii");
    const InstanceStyle style(lines, classes_);
    const auto pose = poses_.at(0);
    if (!pose) {
      return;
    }
    lines.instances("strips").forEachStrip<3>([&](int64_t i, const auto& points) {
      if (!spend(sizeof(PJ::sdk::LinePrimitive) + static_cast<size_t>(points.count) * sizeof(Point3))) {
        return;
      }
      PJ::sdk::LinePrimitive line;
      line.type = PJ::sdk::LineType::kLineStrip;
      setThickness(line, radii.at(i));
      line.color = style.color(i);
      line.points = transformed(points, *pose);
      out_.lines.push_back(std::move(line));
    });
  }

  static std::vector<Point3> transformed(const Values<arrow::FloatType, 3>& points, const Affine& by) {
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
    mesh.color = albedo == nullptr ? InstanceStyle(logged, classes_).color(0) : toColor(*albedo);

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
    PJ::sdk::ModelPrimitive model;
    model.media_type = modelType(asset, *bytes);
    if (model.media_type.empty()) {
      return;
    }
    // PlotJuggler turns glTF models from y up to z up, (x, y, z) -> (x, -z, y), before their scale and pose; Rerun does
    // not. This turns them back.
    constexpr Matrix3 kYUpFromZUp = {1, 0, 0, 0, 0, -1, 0, 1, 0};
    const bool is_gltf = isGltf(model.media_type);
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
        const Vector3& scale = parts->scale;
        placed.pose = {
            pose->translation, toQuaternion(is_gltf ? multiply(parts->rotation, kYUpFromZUp) : parts->rotation)};
        placed.scale = is_gltf ? Vector3{scale.x, scale.z, scale.y} : scale;
        placed.data.assign(bytes->begin(), bytes->end());
      }
    }
  }

  const ComponentRows& rows_;
  const ClassTable& classes_;
  Transforms poses_;
  PJ::sdk::SceneEntity& out_;
  size_t& bytes_left_;
};

}  // namespace

const ComponentTable& sceneComponents() {
  static constexpr ComponentTable kTable{kComponents};
  return kTable;
}

bool hasUnsupportedAsset(const ComponentRows& rows) {
  const Archetype asset(rows, "Asset3D");
  const ComponentRow blob = asset.row("blob");
  const auto bytes = readBlob(blob.column, blob.row);
  return bytes && !bytes->empty() && modelType(asset, *bytes).empty();
}

PJ::sdk::SceneEntities makeSceneEntities(
    const ComponentRows& rows, const ClassTable& classes, std::string id, std::string frame, size_t& bytes_left) {
  PJ::sdk::SceneEntities scene;
  auto& entity = scene.entities.emplace_back();
  entity.id = std::move(id);
  entity.frame_id = std::move(frame);
  // Unstamped and locked to its frame: PlotJuggler places it with the transforms at the cursor, as Rerun does.
  entity.frame_locked = true;
  SceneBuilder(rows, classes, bytes_left, entity).addAll();
  return scene;
}

}  // namespace pj_rerun
