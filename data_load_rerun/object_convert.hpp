// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <optional>
#include <pj_base/builtin/frame_transforms.hpp>
#include <pj_base/builtin/image.hpp>
#include <pj_base/builtin/log.hpp>
#include <pj_base/builtin/point_cloud.hpp>
#include <pj_base/span.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "chunk.hpp"

/// Conversions from the components of one chunk row to PlotJuggler's builtin objects. A function that returns nullopt
/// found the component absent, cleared or in a form PlotJuggler cannot show.
namespace pj_rerun {

/// `rerun.datatypes.ImageFormat`. Enum values are Rerun's own; 0 stands for "not set".
struct ImageFormat {
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t pixel_format = 0;  ///< Set for chroma-subsampled and Bayer images, which leave the two below unset.
  uint8_t color_model = 0;
  uint8_t channel_datatype = 0;
};

[[nodiscard]] std::optional<ImageFormat> readImageFormat(const ComponentColumn* column, int64_t row);
/// First instance of a blob component. The span borrows the chunk.
[[nodiscard]] std::optional<PJ::Span<const uint8_t>> readBlob(const ComponentColumn* column, int64_t row);
[[nodiscard]] std::optional<std::string> readString(const ComponentColumn* column, int64_t row);
[[nodiscard]] std::optional<double> readNumber(const ComponentColumn* column, int64_t row);
/// PlotJuggler's encoding of an uncompressed image, or nullopt when it has none.
[[nodiscard]] std::optional<std::string> imageEncoding(const ImageFormat& format);
/// An image over borrowed pixels; nullopt when the format is unsupported or the buffer too small for it.
[[nodiscard]] std::optional<PJ::sdk::Image> makeImage(const ImageFormat& format, PJ::Span<const uint8_t> pixels);
/// "jpeg" or "png" from the magic bytes: the logged media type is optional.
[[nodiscard]] std::optional<std::string> sniffImageEncoding(PJ::Span<const uint8_t> bytes);

/// Whether makeDepthImage() accepts a buffer of `size` bytes in this format.
[[nodiscard]] bool isDepthSupported(const ImageFormat& format, size_t size);
/// A depth image over `pixels`, or over `storage` when the values need converting to meters. `meter` is the number of
/// stored units per meter; absent, Rerun assumes 1000 for integers and 1 for floats.
[[nodiscard]] std::optional<PJ::sdk::Image> makeDepthImage(
    const ImageFormat& format, std::optional<double> meter, PJ::Span<const uint8_t> pixels,
    std::vector<uint8_t>& storage);

/// A cloud with x, y, z and, when `colors` is given, rgba. `storage` receives the points.
[[nodiscard]] std::optional<PJ::sdk::PointCloud> makePointCloud(
    const ComponentColumn* positions, int64_t row, const ComponentColumn* colors, int64_t colors_row,
    std::vector<uint8_t>& storage);

struct RowTransform {
  PJ::sdk::Vector3 translation;
  PJ::sdk::Quaternion rotation;
  std::optional<std::string> parent_frame;
  std::optional<std::string> child_frame;
  bool lost_scale = false;  ///< The transform also scales, shears or mirrors, which PlotJuggler's cannot express.
};

/// The Transform3D of a row; nullopt when the row has none, or an invalid one (zero quaternion, singular matrix).
[[nodiscard]] std::optional<RowTransform> readTransform(const Chunk& chunk, int64_t row);

[[nodiscard]] PJ::sdk::Log::Level logLevel(std::string_view level);

}  // namespace pj_rerun
