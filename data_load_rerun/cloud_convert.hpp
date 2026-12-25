// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <pj_base/builtin/point_cloud.hpp>
#include <pj_base/span.hpp>
#include <vector>

#include "class_colors.hpp"
#include "component_values.hpp"
#include "object_convert.hpp"

/// Point clouds, logged as such or as a depth image seen by a pinhole camera.
namespace pj_rerun {

/// The components makePointCloud() reads.
[[nodiscard]] const ComponentTable& cloudComponents();

/// The Points3D of an entity: x, y, z and, when logged, rgba (also from the class), radius and class_id. It has no
/// points when there is nothing to draw. `storage` receives them; nullopt when they are too many for a cloud.
[[nodiscard]] std::optional<PJ::sdk::PointCloud> makePointCloud(
    const ComponentRows& rows, const ClassTable& classes, std::vector<uint8_t>& storage);

/// `rerun.encodings.ViewDir`
enum class ViewDir : uint8_t { kUp = 1, kDown = 2, kRight = 3, kLeft = 4, kForward = 5, kBack = 6 };

struct Pinhole {
  std::array<double, 2> focal_length{};
  std::array<double, 2> principal_point{};
  std::optional<std::array<double, 2>> resolution = {};
  /// Where the x, y and z axes of the camera's 3D frame point.
  std::array<ViewDir, 3> axes = {ViewDir::kRight, ViewDir::kDown, ViewDir::kForward};

  bool operator==(const Pinhole&) const = default;
};

/// Whether a row logs a Pinhole. Such a row replaces all of the one before.
[[nodiscard]] bool hasPinhole(const Chunk& chunk, int64_t row);
/// nullopt when the row has no usable one.
[[nodiscard]] std::optional<Pinhole> readPinhole(const Chunk& chunk, int64_t row);

/// The pixels of a depth image in the 3D frame of its camera, in meters. Those without a depth are left out. Arguments
/// as for makeDepthImage().
[[nodiscard]] std::optional<PJ::sdk::PointCloud> makeDepthCloud(
    const ImageFormat& format, std::optional<double> meter, PJ::Span<const uint8_t> pixels, const Pinhole& pinhole,
    std::vector<uint8_t>& storage);

}  // namespace pj_rerun
