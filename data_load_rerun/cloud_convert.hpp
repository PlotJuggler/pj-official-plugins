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

/// The optional fields of a point cloud.
struct CloudFields {
  bool rgba = false;
  bool radius = false;
  bool class_id = false;
};

/// The Points3D of an entity: x, y, z and, when logged or in `always`, rgba (also from the class), radius and class_id.
/// PlotJuggler takes the fields of a topic from its first cloud. It has no points when there is nothing to draw.
/// `storage` receives them; nullopt when they are too many for a cloud.
[[nodiscard]] std::optional<PJ::sdk::PointCloud> makePointCloud(
    const ComponentRows& rows, const ClassTable& classes, std::vector<uint8_t>& storage,
    const CloudFields& always = {});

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

[[nodiscard]] bool isPinholeComponent(std::string_view component);
/// nullopt when the components make up no usable one.
[[nodiscard]] std::optional<Pinhole> readPinhole(const ComponentRows& rows);
/// The camera for an image of `size`: it can be calibrated at another resolution. Without a resolution it is as given.
[[nodiscard]] Pinhole scaledTo(Pinhole pinhole, const std::array<double, 2>& size);
/// Takes the camera's 3D frame to x right, y down, z forward.
[[nodiscard]] Matrix3 rdfFromCamera(const Pinhole& pinhole);

/// The pixels of a depth image in the 3D frame of its camera, in meters. Those without a depth are left out. Arguments
/// as for makeDepthImage().
[[nodiscard]] std::optional<PJ::sdk::PointCloud> makeDepthCloud(
    const ImageFormat& format, std::optional<double> meter, PJ::Span<const uint8_t> pixels, const Pinhole& pinhole,
    std::vector<uint8_t>& storage);

}  // namespace pj_rerun
