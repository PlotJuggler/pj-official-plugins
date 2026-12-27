// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <optional>
#include <pj_base/builtin/frame_transforms.hpp>
#include <pj_base/builtin/image.hpp>
#include <pj_base/builtin/log.hpp>
#include <pj_base/span.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "chunk.hpp"
#include "class_colors.hpp"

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
/// PlotJuggler's encoding of what makeImage() makes of an uncompressed image, or nullopt when it cannot show it.
[[nodiscard]] std::optional<std::string> imageEncoding(const ImageFormat& format);
/// Whether makeImage() accepts a buffer of `size` bytes in this format.
[[nodiscard]] bool isImageSupported(const ImageFormat& format, size_t size);
/// An image over `pixels`, or over `storage` when they need converting to RGB.
[[nodiscard]] std::optional<PJ::sdk::Image> makeImage(
    const ImageFormat& format, PJ::Span<const uint8_t> pixels, std::vector<uint8_t>& storage);
/// "jpeg" or "png" from the magic bytes: the logged media type is optional.
[[nodiscard]] std::optional<std::string> sniffImageEncoding(PJ::Span<const uint8_t> bytes);

/// Whether makeDepthImage() accepts a buffer of `size` bytes in this format.
[[nodiscard]] bool isDepthSupported(const ImageFormat& format, size_t size);
/// A depth image over `pixels`, or over `storage` when the values need converting to meters. `meter` is the number of
/// stored units per meter; absent, Rerun assumes 1000 for integers and 1 for floats.
[[nodiscard]] std::optional<PJ::sdk::Image> makeDepthImage(
    const ImageFormat& format, std::optional<double> meter, PJ::Span<const uint8_t> pixels,
    std::vector<uint8_t>& storage);

/// A depth image in a file format, passed through as it is. nullopt unless it is a 16-bit gray PNG in millimeters, the
/// only one PlotJuggler reads. `meter` as above.
[[nodiscard]] std::optional<PJ::sdk::Image> makeEncodedDepthImage(
    std::optional<double> meter, PJ::Span<const uint8_t> bytes);

/// Whether makeSegmentationImage() accepts a buffer of `size` bytes in this format.
[[nodiscard]] bool isSegmentationSupported(const ImageFormat& format, size_t size);
/// The class ids in `pixels` (8 or 16 bits) as colors, in `storage`. Class 0 is transparent unless it has a color.
[[nodiscard]] std::optional<PJ::sdk::Image> makeSegmentationImage(
    const ImageFormat& format, const ClassTable& classes, PJ::Span<const uint8_t> pixels,
    std::vector<uint8_t>& storage);

struct RowTransform {
  PJ::sdk::Vector3 translation;
  PJ::sdk::Quaternion rotation;
  bool lost_scale = false;  ///< The transform also scales, shears or mirrors, which PlotJuggler's cannot express.
};

/// Whether it is a component of Transform3D that places something.
[[nodiscard]] bool isTransformComponent(std::string_view component);
/// The Transform3D that the components make up; nullopt when it is invalid (zero quaternion, singular matrix).
[[nodiscard]] std::optional<RowTransform> readTransform(const ComponentRows& rows);

/// PlotJuggler's name of a `rerun.components.VideoCodec`; empty when it cannot show it.
[[nodiscard]] std::string videoFormat(std::optional<double> codec);

[[nodiscard]] PJ::sdk::Log::Level logLevel(std::string_view level);

}  // namespace pj_rerun
