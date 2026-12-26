// SPDX-License-Identifier: MIT
#include "cloud_convert.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

namespace pj_rerun {
namespace {

using Datatype = PJ::sdk::PointField::Datatype;

constexpr ComponentSpec kComponents[] = {
    {"Points3D:positions", ValueType::kVec3, ComponentRole::kPrimary},
    {"Points3D:colors", ValueType::kU32},
    {"Points3D:radii", ValueType::kFloat},
    {"Points3D:class_ids", ValueType::kU16},
    {"Points3D:keypoint_ids", ValueType::kU16},
    {"InstancePoses3D:translations", ValueType::kVec3, ComponentRole::kPose},
    {"InstancePoses3D:quaternions", ValueType::kVec4, ComponentRole::kPose},
    {"InstancePoses3D:rotation_axis_angles", ValueType::kAxisAngle, ComponentRole::kPose},
    {"InstancePoses3D:scales", ValueType::kVec3, ComponentRole::kPose},
    {"InstancePoses3D:mat3x3", ValueType::kMat3, ComponentRole::kPose},
};

/// A cloud with x, y and z.
PJ::sdk::PointCloud emptyCloud() {
  PJ::sdk::PointCloud cloud;
  cloud.fields = {{"x", 0, Datatype::kFloat32, 1}, {"y", 4, Datatype::kFloat32, 1}, {"z", 8, Datatype::kFloat32, 1}};
  cloud.point_step = 12;
  return cloud;
}

/// Adds a field; returns its offset.
uint32_t addField(PJ::sdk::PointCloud& cloud, const char* name, Datatype type) {
  const uint32_t offset = cloud.point_step;
  cloud.fields.push_back({name, offset, type, 1});
  cloud.point_step += PJ::sdk::bytesPerElement(type);
  return offset;
}

/// Whether the sizes of a cloud of `points` fit its 32-bit fields.
bool fits(const PJ::sdk::PointCloud& cloud, uint64_t points) {
  return points <= std::numeric_limits<uint32_t>::max() / cloud.point_step;
}

void setData(PJ::sdk::PointCloud& cloud, const std::vector<uint8_t>& storage) {
  cloud.width = static_cast<uint32_t>(storage.size() / cloud.point_step);
  cloud.height = 1;
  cloud.row_step = static_cast<uint32_t>(storage.size());
  cloud.data = PJ::Span<const uint8_t>(storage.data(), storage.size());
}

/// Component `axis` of a point given as right, down, forward.
float along(ViewDir axis, const std::array<float, 3>& rdf) {
  switch (axis) {
    case ViewDir::kRight:
      return rdf[0];
    case ViewDir::kLeft:
      return -rdf[0];
    case ViewDir::kDown:
      return rdf[1];
    case ViewDir::kUp:
      return -rdf[1];
    case ViewDir::kForward:
      return rdf[2];
    case ViewDir::kBack:
      return -rdf[2];
  }
  return 0;
}

constexpr std::string_view kPinholeComponents[] = {
    "Pinhole:image_from_camera", "Pinhole:resolution", "Pinhole:camera_xyz", "Pinhole:child_frame",
    "Pinhole:parent_frame"};

}  // namespace

const ComponentTable& cloudComponents() {
  static constexpr ComponentTable kTable{kComponents};
  return kTable;
}

std::optional<PJ::sdk::PointCloud> makePointCloud(
    const ComponentRows& rows, const ClassTable& classes, std::vector<uint8_t>& storage, const CloudFields& always) {
  const Archetype points(rows, "Points3D");
  auto positions = points.values<arrow::FloatType, 3>("positions");
  const auto radii = points.values<arrow::FloatType>("radii");
  const auto class_ids = points.values<arrow::UInt16Type>("class_ids");
  const InstanceStyle style(points, classes);

  PJ::sdk::PointCloud cloud = emptyCloud();
  const uint32_t rgba_at = always.rgba || style.hasColors() ? addField(cloud, "rgba", Datatype::kUint32) : 0;
  const uint32_t radius_at = always.radius || radii.count > 0 ? addField(cloud, "radius", Datatype::kFloat32) : 0;
  const uint32_t class_at = always.class_id || class_ids.count > 0 ? addField(cloud, "class_id", Datatype::kUint16) : 0;
  if (!fits(cloud, static_cast<uint64_t>(positions.count))) {
    return std::nullopt;
  }

  // As for arrows and lines, Rerun applies only the first instance pose; an invalid one hides the points.
  const Transforms poses(Archetype(rows, "InstancePoses3D"), "translations");
  const bool posed = poses.count() > 0;
  const auto pose = poses.at(0);
  if (!pose) {
    positions.count = 0;
  }

  storage.assign(static_cast<size_t>(positions.count) * cloud.point_step, 0);
  uint8_t* out = storage.data();
  for (int64_t i = 0; i < positions.count; ++i, out += cloud.point_step) {
    if (posed) {
      const auto moved = apply(*pose, *positions.vector(i));
      const std::array<float, 3> xyz = {
          static_cast<float>(moved.x), static_cast<float>(moved.y), static_cast<float>(moved.z)};
      std::memcpy(out, xyz.data(), sizeof(xyz));
    } else {
      std::memcpy(out, positions.at(i), 3 * sizeof(float));
    }
    if (rgba_at != 0) {
      const auto color = style.color(i);
      const std::array<uint8_t, 4> rgba = {color.r, color.g, color.b, color.a};
      std::memcpy(out + rgba_at, rgba.data(), sizeof(rgba));
    }
    if (radius_at != 0 && radii.count > 0) {
      std::memcpy(out + radius_at, radii.at(i), sizeof(float));
    }
    if (class_at != 0 && class_ids.count > 0) {
      std::memcpy(out + class_at, class_ids.at(i), sizeof(uint16_t));
    }
  }
  setData(cloud, storage);
  return cloud;
}

bool isPinholeComponent(std::string_view component) {
  return std::find(std::begin(kPinholeComponents), std::end(kPinholeComponents), component) !=
         std::end(kPinholeComponents);
}

std::optional<Pinhole> readPinhole(const ComponentRows& rows) {
  const Archetype logged(rows, "Pinhole");
  const auto m = logged.values<arrow::FloatType, 9>("image_from_camera").numbers(0);
  if (!m || !std::all_of(m->begin(), m->end(), [](double v) { return std::isfinite(v); }) || (*m)[0] == 0 ||
      (*m)[4] == 0) {
    return std::nullopt;
  }
  Pinhole out;
  // Column-major.
  out.focal_length = {(*m)[0], (*m)[4]};
  out.principal_point = {(*m)[6], (*m)[7]};
  out.resolution = logged.values<arrow::FloatType, 2>("resolution").numbers(0);
  if (out.resolution && !std::all_of(out.resolution->begin(), out.resolution->end(), [](double v) {
        return std::isfinite(v) && v > 0;
      })) {
    out.resolution.reset();
  }
  if (const uint8_t* dirs = logged.values<arrow::UInt8Type, 3>("camera_xyz").at(0)) {
    unsigned used = 0;
    for (size_t i = 0; i < 3; ++i) {
      if (dirs[i] < 1 || dirs[i] > 6) {
        return std::nullopt;
      }
      used |= 1U << ((dirs[i] - 1U) / 2);  // up/down, right/left, forward/back
      out.axes[i] = static_cast<ViewDir>(dirs[i]);
    }
    if (used != 7) {
      return std::nullopt;
    }
  }
  return out;
}

Pinhole scaledTo(Pinhole pinhole, const std::array<double, 2>& size) {
  if (pinhole.resolution) {
    for (size_t axis = 0; axis < 2; ++axis) {
      const double scale = size[axis] / (*pinhole.resolution)[axis];
      pinhole.focal_length[axis] *= scale;
      pinhole.principal_point[axis] *= scale;
    }
    pinhole.resolution = size;
  }
  return pinhole;
}

Matrix3 rdfFromCamera(const Pinhole& pinhole) {
  Matrix3 out{};
  for (size_t axis = 0; axis < 3; ++axis) {
    for (size_t i = 0; i < 3; ++i) {
      std::array<float, 3> unit{};
      unit[i] = 1;
      out[axis * 3 + i] = static_cast<double>(along(pinhole.axes[axis], unit));
    }
  }
  return out;
}

std::optional<PJ::sdk::PointCloud> makeDepthCloud(
    const ImageFormat& format, std::optional<double> meter, PJ::Span<const uint8_t> pixels, const Pinhole& pinhole,
    std::vector<uint8_t>& storage) {
  std::vector<uint8_t> converted;
  const auto depth = makeDepthImage(format, meter, pixels, converted);
  PJ::sdk::PointCloud cloud = emptyCloud();
  if (!depth || !fits(cloud, static_cast<uint64_t>(depth->width) * depth->height)) {
    return std::nullopt;
  }
  const bool millimeters = depth->encoding == "16UC1";
  const Pinhole camera = scaledTo(pinhole, {static_cast<double>(depth->width), static_cast<double>(depth->height)});
  const auto ray = [&](size_t axis, uint32_t pixel) {
    return (pixel - camera.principal_point[axis]) / camera.focal_length[axis];
  };

  storage.clear();
  storage.reserve(static_cast<size_t>(depth->width) * depth->height * cloud.point_step);
  const uint8_t* in = depth->data.data();
  for (uint32_t row = 0; row < depth->height; ++row) {
    const double down = ray(1, row);
    for (uint32_t column = 0; column < depth->width; ++column) {
      float z = 0;
      if (millimeters) {
        uint16_t value = 0;
        std::memcpy(&value, in, sizeof(value));
        in += sizeof(value);
        z = static_cast<float>(value) / 1000.0F;
      } else {
        std::memcpy(&z, in, sizeof(z));
        in += sizeof(z);
      }
      if (!std::isfinite(z) || z <= 0) {
        continue;
      }
      const std::array<float, 3> rdf = {
          static_cast<float>(ray(0, column) * static_cast<double>(z)),
          static_cast<float>(down * static_cast<double>(z)), z};
      const std::array<float, 3> xyz = {
          along(pinhole.axes[0], rdf), along(pinhole.axes[1], rdf), along(pinhole.axes[2], rdf)};
      const auto* bytes = reinterpret_cast<const uint8_t*>(xyz.data());
      storage.insert(storage.end(), bytes, bytes + sizeof(xyz));
    }
  }
  setData(cloud, storage);
  return cloud;
}

}  // namespace pj_rerun
