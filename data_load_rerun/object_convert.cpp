// SPDX-License-Identifier: MIT
#include "object_convert.hpp"

#include <arrow/util/float16.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

#include "scalar_fields.hpp"
#include "transform_math.hpp"

namespace pj_rerun {
namespace {

// rerun.datatypes.ColorModel
enum ColorModel : uint8_t { kL = 1, kRgb = 2, kRgba = 3, kBgr = 4, kBgra = 5 };
// rerun.datatypes.ChannelDatatype
enum ChannelDatatype : uint8_t {
  kU8 = 6,
  kI8 = 7,
  kU16 = 8,
  kI16 = 9,
  kU32 = 10,
  kI32 = 11,
  kU64 = 12,
  kI64 = 13,
  kF16 = 33,
  kF32 = 34,
  kF64 = 35
};
// rerun.datatypes.PixelFormat (the ones PlotJuggler can show, or that are converted)
enum PixelFormat : uint8_t {
  kNv12 = 26,
  kYuy2 = 27,
  kY8FullRange = 30,
  kBayerRggb8 = 128,
  kBayerBggr8 = 129,
  kBayerGbrg8 = 130,
  kBayerGrbg8 = 131
};

/// Position of the first instance of `row` in the column's values array.
std::optional<int64_t> firstInstance(const ComponentColumn* column, int64_t row) {
  if (column == nullptr || column->count(row) == 0) {
    return std::nullopt;
  }
  const int64_t index = column->data->value_offset(row);
  return column->data->values()->IsNull(index) ? std::nullopt : std::optional(index);
}

std::optional<double> toDouble(const PJ::sdk::ValueRef& value) {
  return std::visit(
      [](const auto& v) -> std::optional<double> {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_arithmetic_v<T>) {
          return static_cast<double>(v);
        } else {
          return std::nullopt;
        }
      },
      value);
}

/// The `N` numbers of the first instance of a fixed-size vector component.
template <size_t N>
std::optional<std::array<double, N>> readVector(const ComponentRow& at) {
  const auto& [column, row] = at;
  const auto index = firstInstance(column, row);
  if (!index) {
    return std::nullopt;
  }
  const LeafReader reader(column->data->values());
  if (reader.leafCount() != N) {
    return std::nullopt;
  }
  std::array<double, N> out{};
  for (size_t i = 0; i < N; ++i) {
    const auto value = toDouble(reader.value(i, *index));
    if (!value) {
      return std::nullopt;
    }
    out[i] = *value;
  }
  return out;
}

template <typename ListArray>
std::optional<PJ::Span<const uint8_t>> byteList(const arrow::Array& array, int64_t index) {
  const auto& list = static_cast<const ListArray&>(array);
  if (list.value_type()->id() != arrow::Type::UINT8) {
    return std::nullopt;
  }
  const auto& bytes = static_cast<const arrow::UInt8Array&>(*list.values());
  return PJ::Span<const uint8_t>(
      bytes.raw_values() + list.value_offset(index), static_cast<size_t>(list.value_length(index)));
}

size_t channelSize(uint8_t datatype) {
  switch (datatype) {
    case kU8:
    case kI8:
      return 1;
    case kU16:
    case kI16:
    case kF16:
      return 2;
    case kU32:
    case kI32:
    case kF32:
      return 4;
    case kU64:
    case kI64:
    case kF64:
      return 8;
    default:
      return 0;
  }
}

template <typename T>
double loadAs(const uint8_t* bytes) {
  T value;
  std::memcpy(&value, bytes, sizeof(T));
  return static_cast<double>(value);
}

double loadChannel(uint8_t datatype, const uint8_t* bytes) {
  switch (datatype) {
    case kU8:
      return loadAs<uint8_t>(bytes);
    case kI8:
      return loadAs<int8_t>(bytes);
    case kU16:
      return loadAs<uint16_t>(bytes);
    case kI16:
      return loadAs<int16_t>(bytes);
    case kU32:
      return loadAs<uint32_t>(bytes);
    case kI32:
      return loadAs<int32_t>(bytes);
    case kU64:
      return loadAs<uint64_t>(bytes);
    case kI64:
      return loadAs<int64_t>(bytes);
    case kF16: {
      uint16_t bits;
      std::memcpy(&bits, bytes, sizeof(bits));
      return arrow::util::Float16::FromBits(bits).ToDouble();
    }
    case kF32:
      return loadAs<float>(bytes);
    case kF64:
      return loadAs<double>(bytes);
    default:
      return std::numeric_limits<double>::quiet_NaN();
  }
}

uint64_t pixelSize(std::string_view encoding) {
  if (encoding == "mono16") {
    return 2;
  }
  if (encoding == "rgb8" || encoding == "bgr8") {
    return 3;
  }
  return encoding == "rgba8" || encoding == "bgra8" ? 4 : 1;
}

/// BT.601, limited range, in units of 1/65536. The size of `in` was checked by isImageSupported().
void yuvToRgb(const ImageFormat& format, const uint8_t* in, std::vector<uint8_t>& out) {
  const size_t width = format.width;
  const size_t height = format.height;
  out.resize(width * height * 3);
  uint8_t* rgb = out.data();
  const auto channel = [](int scaled) { return static_cast<uint8_t>(std::clamp((scaled + 32768) / 65536, 0, 255)); };
  for (size_t row = 0; row < height; ++row) {
    for (size_t column = 0; column < width; ++column) {
      const size_t pair = column / 2 * 2;
      const uint8_t* luma = nullptr;
      const uint8_t* u = nullptr;
      const uint8_t* v = nullptr;
      if (format.pixel_format == kNv12) {  // all of Y, then rows of U V at half the resolution
        luma = in + row * width + column;
        u = in + (height + row / 2) * width + pair;
        v = u + 1;
      } else {  // Y0 U Y1 V
        const uint8_t* block = in + (row * width + pair) * 2;
        luma = block + (column - pair) * 2;
        u = block + 1;
        v = block + 3;
      }
      const int c = 76309 * (*luma - 16);
      const int d = *u - 128;
      const int e = *v - 128;
      *rgb++ = channel(c + 104597 * e);
      *rgb++ = channel(c - 25675 * d - 53279 * e);
      *rgb++ = channel(c + 132201 * d);
    }
  }
}

}  // namespace

std::optional<ImageFormat> readImageFormat(const ComponentColumn* column, int64_t row) {
  const auto index = firstInstance(column, row);
  if (!index || column->data->value_type()->id() != arrow::Type::STRUCT) {
    return std::nullopt;
  }
  const auto& record = static_cast<const arrow::StructArray&>(*column->data->values());
  const auto number = [&](const char* name) -> uint32_t {
    const auto field = record.GetFieldByName(name);
    if (field == nullptr || field->IsNull(*index)) {
      return 0;
    }
    if (field->type_id() == arrow::Type::UINT32) {
      return static_cast<const arrow::UInt32Array&>(*field).Value(*index);
    }
    return field->type_id() == arrow::Type::UINT8 ? static_cast<const arrow::UInt8Array&>(*field).Value(*index) : 0;
  };
  return ImageFormat{
      .width = number("width"),
      .height = number("height"),
      .pixel_format = static_cast<uint8_t>(number("pixel_format")),
      .color_model = static_cast<uint8_t>(number("color_model")),
      .channel_datatype = static_cast<uint8_t>(number("channel_datatype"))};
}

std::optional<PJ::Span<const uint8_t>> readBlob(const ComponentColumn* column, int64_t row) {
  const auto index = firstInstance(column, row);
  if (!index) {
    return std::nullopt;
  }
  const arrow::Array& values = *column->data->values();
  const auto fromView = [](std::string_view view) {
    return PJ::Span<const uint8_t>(reinterpret_cast<const uint8_t*>(view.data()), view.size());
  };
  switch (values.type_id()) {
    case arrow::Type::LIST:
      return byteList<arrow::ListArray>(values, *index);
    case arrow::Type::LARGE_LIST:
      return byteList<arrow::LargeListArray>(values, *index);
    case arrow::Type::BINARY:
      return fromView(static_cast<const arrow::BinaryArray&>(values).GetView(*index));
    case arrow::Type::LARGE_BINARY:
      return fromView(static_cast<const arrow::LargeBinaryArray&>(values).GetView(*index));
    default:
      return std::nullopt;
  }
}

std::optional<std::string> readString(const ComponentColumn* column, int64_t row) {
  const auto index = firstInstance(column, row);
  if (!index || column->data->value_type()->id() != arrow::Type::STRING) {
    return std::nullopt;
  }
  return static_cast<const arrow::StringArray&>(*column->data->values()).GetString(*index);
}

std::optional<double> readNumber(const ComponentColumn* column, int64_t row) {
  const auto index = firstInstance(column, row);
  if (!index) {
    return std::nullopt;
  }
  const LeafReader reader(column->data->values());
  return reader.leafCount() == 1 ? toDouble(reader.value(0, *index)) : std::nullopt;
}

std::optional<std::string> imageEncoding(const ImageFormat& format) {
  switch (format.pixel_format) {
    case 0:
      break;
    case kNv12:
    case kYuy2:
      return "rgb8";
    case kY8FullRange:
      return "mono8";
    case kBayerRggb8:
      return "bayer_rggb8";
    case kBayerBggr8:
      return "bayer_bggr8";
    case kBayerGbrg8:
      return "bayer_gbrg8";
    case kBayerGrbg8:
      return "bayer_grbg8";
    default:
      return std::nullopt;
  }
  if (format.channel_datatype == kU16 && format.color_model == kL) {
    return "mono16";
  }
  if (format.channel_datatype != kU8) {
    return std::nullopt;
  }
  switch (format.color_model) {
    case kL:
      return "mono8";
    case kRgb:
      return "rgb8";
    case kRgba:
      return "rgba8";
    case kBgr:
      return "bgr8";
    case kBgra:
      return "bgra8";
    default:
      return std::nullopt;
  }
}

bool isImageSupported(const ImageFormat& format, size_t size) {
  const auto encoding = imageEncoding(format);
  if (!encoding || format.width == 0 || format.height == 0 ||
      pixelSize(*encoding) * format.width > std::numeric_limits<uint32_t>::max()) {
    return false;
  }
  if (format.pixel_format == kNv12) {
    return format.width % 2 == 0 && format.height % 2 == 0 &&
           size / format.width >= static_cast<uint64_t>(format.height) + format.height / 2;
  }
  if (format.pixel_format == kYuy2) {
    return format.width % 2 == 0 && size / format.width / 2 >= format.height;
  }
  return size / (pixelSize(*encoding) * format.width) >= format.height;
}

std::optional<PJ::sdk::Image> makeImage(
    const ImageFormat& format, PJ::Span<const uint8_t> pixels, std::vector<uint8_t>& storage) {
  if (!isImageSupported(format, pixels.size())) {
    return std::nullopt;
  }
  PJ::sdk::Image image;
  image.width = format.width;
  image.height = format.height;
  image.encoding = *imageEncoding(format);
  image.row_step = static_cast<uint32_t>(pixelSize(image.encoding) * format.width);
  image.data = pixels;
  if (format.pixel_format == kNv12 || format.pixel_format == kYuy2) {
    yuvToRgb(format, pixels.data(), storage);
    image.data = PJ::Span<const uint8_t>(storage.data(), storage.size());
  }
  return image;
}

std::optional<std::string> sniffImageEncoding(PJ::Span<const uint8_t> bytes) {
  if (bytes.size() >= 3 && std::memcmp(bytes.data(), "\xFF\xD8\xFF", 3) == 0) {
    return "jpeg";
  }
  if (bytes.size() >= 8 && std::memcmp(bytes.data(), "\x89PNG\r\n\x1A\n", 8) == 0) {
    return "png";
  }
  return std::nullopt;
}

bool isDepthSupported(const ImageFormat& format, size_t size) {
  const size_t channel = channelSize(format.channel_datatype);
  const uint64_t count = static_cast<uint64_t>(format.width) * format.height;
  // A row of the image has up to 4 bytes per pixel, in a 32-bit size.
  return channel != 0 && count != 0 && size / channel >= count &&
         format.width <= std::numeric_limits<uint32_t>::max() / sizeof(float);
}

std::optional<PJ::sdk::Image> makeDepthImage(
    const ImageFormat& format, std::optional<double> meter, PJ::Span<const uint8_t> pixels,
    std::vector<uint8_t>& storage) {
  if (!isDepthSupported(format, pixels.size())) {
    return std::nullopt;
  }
  const size_t size = channelSize(format.channel_datatype);
  const uint64_t count = static_cast<uint64_t>(format.width) * format.height;
  const bool is_float = format.channel_datatype >= kF16;
  const double units_per_meter = meter && std::isfinite(*meter) && *meter > 0 ? *meter : (is_float ? 1.0 : 1000.0);

  PJ::sdk::Image depth;
  depth.width = format.width;
  depth.height = format.height;
  if (format.channel_datatype == kU16 && units_per_meter == 1000.0) {
    depth.encoding = "16UC1";
    depth.data = PJ::Span<const uint8_t>(pixels.data(), static_cast<size_t>(count) * size);
  } else if (format.channel_datatype == kF32 && units_per_meter == 1.0) {
    depth.encoding = "32FC1";
    depth.data = PJ::Span<const uint8_t>(pixels.data(), static_cast<size_t>(count) * size);
  } else {
    storage.resize(static_cast<size_t>(count) * sizeof(float));
    for (size_t i = 0; i < count; ++i) {
      const auto value =
          static_cast<float>(loadChannel(format.channel_datatype, pixels.data() + i * size) / units_per_meter);
      std::memcpy(storage.data() + i * sizeof(float), &value, sizeof(float));
    }
    depth.encoding = "32FC1";
    depth.data = PJ::Span<const uint8_t>(storage.data(), storage.size());
  }
  depth.row_step = static_cast<uint32_t>(depth.data.size() / depth.height);
  return depth;
}

std::optional<PJ::sdk::Image> makeEncodedDepthImage(std::optional<double> meter, PJ::Span<const uint8_t> bytes) {
  // The signature, then the header chunk: length, "IHDR", width, height, bits per sample, color type.
  constexpr size_t kHeaderEnd = 26;
  constexpr uint8_t kGray = 0;
  if (sniffImageEncoding(bytes) != "png" || bytes.size() < kHeaderEnd || bytes[24] != 16 || bytes[25] != kGray ||
      (meter && *meter != 1000.0)) {
    return std::nullopt;
  }
  const auto bigEndian = [&](size_t at) {
    return static_cast<uint32_t>(bytes[at]) << 24U | static_cast<uint32_t>(bytes[at + 1]) << 16U |
           static_cast<uint32_t>(bytes[at + 2]) << 8U | static_cast<uint32_t>(bytes[at + 3]);
  };
  PJ::sdk::Image image;
  image.width = bigEndian(16);
  image.height = bigEndian(20);
  // What PlotJuggler takes for a PNG of millimeters.
  image.encoding = "compressedDepth";
  image.data = bytes;
  return image;
}

bool isSegmentationSupported(const ImageFormat& format, size_t size) {
  const uint64_t count = static_cast<uint64_t>(format.width) * format.height;
  const size_t id_size = channelSize(format.channel_datatype);
  return format.pixel_format == 0 && (format.channel_datatype == kU8 || format.channel_datatype == kU16) &&
         count != 0 && size / id_size >= count && format.width <= std::numeric_limits<uint32_t>::max() / 4;
}

std::optional<PJ::sdk::Image> makeSegmentationImage(
    const ImageFormat& format, const ClassTable& classes, PJ::Span<const uint8_t> pixels,
    std::vector<uint8_t>& storage) {
  if (!isSegmentationSupported(format, pixels.size())) {
    return std::nullopt;
  }
  const bool wide = format.channel_datatype == kU16;
  std::vector<PJ::sdk::ColorRGBA> colors(wide ? 65536 : 256);
  for (size_t id = 1; id < colors.size(); ++id) {
    colors[id] = automaticColor(static_cast<uint16_t>(id));
  }
  colors[0] = {0, 0, 0, 0};  // the background, as in Rerun
  for (const auto& [id, info] : classes) {
    if (id < colors.size() && info.color) {
      colors[id] = *info.color;
    }
  }
  const size_t count = static_cast<size_t>(format.width) * format.height;
  storage.resize(count * 4);
  for (size_t i = 0; i < count; ++i) {
    uint16_t id = 0;
    if (wide) {
      std::memcpy(&id, pixels.data() + i * 2, sizeof(id));
    } else {
      id = pixels[i];
    }
    const auto& color = colors[id];
    const std::array<uint8_t, 4> rgba = {color.r, color.g, color.b, color.a};
    std::memcpy(storage.data() + i * 4, rgba.data(), sizeof(rgba));
  }
  PJ::sdk::Image image;
  image.width = format.width;
  image.height = format.height;
  image.encoding = "rgba8";
  image.row_step = format.width * 4;
  image.data = PJ::Span<const uint8_t>(storage.data(), storage.size());
  return image;
}

bool isTransformComponent(std::string_view component) {
  // Rerun up to 0.27 kept the length of the drawn axes here.
  return component.rfind("Transform3D:", 0) == 0 && component != "Transform3D:axis_length";
}

std::optional<RowTransform> readTransform(const ComponentRows& rows) {
  const Archetype logged(rows, "Transform3D");
  const auto linear = composeLinear(
      readVector<4>(logged.row("rotation_axis_angle")), readVector<4>(logged.row("quaternion")),
      readVector<3>(logged.row("scale")), readVector<9>(logged.row("mat3x3")));
  if (!linear) {
    return std::nullopt;
  }

  bool rigid = true;
  const auto rotation = orthonormalize(*linear, rigid);
  if (!rotation) {
    return std::nullopt;
  }
  RowTransform out;
  out.lost_scale = !rigid;
  out.rotation = toQuaternion(*rotation);
  if (const auto v = readVector<3>(logged.row("translation"))) {
    out.translation = {(*v)[0], (*v)[1], (*v)[2]};
  }
  constexpr double kChildFromParent = 2;
  const ComponentRow relation = logged.row("relation");
  const auto parts = decompose(*linear);
  if (parts && readNumber(relation.column, relation.row) == kChildFromParent) {
    const Matrix3& r = parts->rotation;
    const auto& s = parts->scale;
    const auto t = out.translation;
    out.translation = {
        -(r[0] * t.x + r[1] * t.y + r[2] * t.z) / s.x, -(r[3] * t.x + r[4] * t.y + r[5] * t.z) / s.y,
        -(r[6] * t.x + r[7] * t.y + r[8] * t.z) / s.z};
    out.rotation = {-out.rotation.x, -out.rotation.y, -out.rotation.z, out.rotation.w};
  }
  return out;
}

std::string videoFormat(std::optional<double> codec) {
  // Fourcc codes.
  if (codec == double{0x61766331}) {
    return "h264";
  }
  if (codec == double{0x68657631}) {
    return "h265";
  }
  return codec == double{0x61763031} ? "av1" : "";
}

PJ::sdk::Log::Level logLevel(std::string_view level) {
  using Level = PJ::sdk::Log::Level;
  if (level == "CRITICAL") {
    return Level::kFatal;
  }
  if (level == "ERROR") {
    return Level::kError;
  }
  if (level == "WARN") {
    return Level::kWarning;
  }
  if (level == "INFO") {
    return Level::kInfo;
  }
  if (level == "DEBUG" || level == "TRACE") {
    return Level::kDebug;
  }
  return Level::kUnknown;
}

}  // namespace pj_rerun
