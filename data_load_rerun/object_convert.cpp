// SPDX-License-Identifier: MIT
#include "object_convert.hpp"

#include <arrow/util/float16.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

#include "scalar_fields.hpp"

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
// rerun.datatypes.PixelFormat (the ones PlotJuggler can show)
enum PixelFormat : uint8_t {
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
std::optional<std::array<double, N>> readVector(const ComponentColumn* column, int64_t row) {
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

/// Column-major, as Rerun stores them.
using Matrix3 = std::array<double, 9>;

Matrix3 multiply(const Matrix3& a, const Matrix3& b) {
  Matrix3 out{};
  for (size_t column = 0; column < 3; ++column) {
    for (size_t row = 0; row < 3; ++row) {
      for (size_t k = 0; k < 3; ++k) {
        out[column * 3 + row] += a[k * 3 + row] * b[column * 3 + k];
      }
    }
  }
  return out;
}

std::optional<PJ::sdk::Quaternion> normalized(const PJ::sdk::Quaternion& q) {
  const double norm = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
  if (!std::isfinite(norm) || norm < 1e-9) {
    return std::nullopt;
  }
  return PJ::sdk::Quaternion{q.x / norm, q.y / norm, q.z / norm, q.w / norm};
}

Matrix3 toMatrix(const PJ::sdk::Quaternion& q) {
  return {1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y + q.w * q.z),     2 * (q.x * q.z - q.w * q.y),
          2 * (q.x * q.y - q.w * q.z),     1 - 2 * (q.x * q.x + q.z * q.z), 2 * (q.y * q.z + q.w * q.x),
          2 * (q.x * q.z + q.w * q.y),     2 * (q.y * q.z - q.w * q.x),     1 - 2 * (q.x * q.x + q.y * q.y)};
}

PJ::sdk::Quaternion toQuaternion(const Matrix3& m) {
  const auto at = [&](size_t row, size_t column) { return m[column * 3 + row]; };
  // Shepperd's method: divide by the largest of the four components.
  const double trace = at(0, 0) + at(1, 1) + at(2, 2);
  PJ::sdk::Quaternion q;
  if (trace > 0) {
    const double s = 2 * std::sqrt(1 + trace);
    q = {(at(2, 1) - at(1, 2)) / s, (at(0, 2) - at(2, 0)) / s, (at(1, 0) - at(0, 1)) / s, s / 4};
  } else if (at(0, 0) > at(1, 1) && at(0, 0) > at(2, 2)) {
    const double s = 2 * std::sqrt(1 + at(0, 0) - at(1, 1) - at(2, 2));
    q = {s / 4, (at(0, 1) + at(1, 0)) / s, (at(0, 2) + at(2, 0)) / s, (at(2, 1) - at(1, 2)) / s};
  } else if (at(1, 1) > at(2, 2)) {
    const double s = 2 * std::sqrt(1 + at(1, 1) - at(0, 0) - at(2, 2));
    q = {(at(0, 1) + at(1, 0)) / s, s / 4, (at(1, 2) + at(2, 1)) / s, (at(0, 2) - at(2, 0)) / s};
  } else {
    const double s = 2 * std::sqrt(1 + at(2, 2) - at(0, 0) - at(1, 1));
    q = {(at(0, 2) + at(2, 0)) / s, (at(1, 2) + at(2, 1)) / s, s / 4, (at(1, 0) - at(0, 1)) / s};
  }
  return normalized(q).value_or(PJ::sdk::Quaternion{});
}

/// Rotation part of `m` by Gram-Schmidt. Sets `rigid` to whether `m` already was that rotation.
std::optional<Matrix3> orthonormalize(const Matrix3& m, bool& rigid) {
  constexpr double kTolerance = 1e-3;
  Matrix3 out = m;
  for (size_t column = 0; column < 3; ++column) {
    double* axis = &out[column * 3];
    for (size_t previous = 0; previous < column; ++previous) {
      const double* other = &out[previous * 3];
      const double dot = axis[0] * other[0] + axis[1] * other[1] + axis[2] * other[2];
      for (size_t i = 0; i < 3; ++i) {
        axis[i] -= dot * other[i];
      }
    }
    const double norm = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (!std::isfinite(norm) || norm < 1e-12) {
      return std::nullopt;
    }
    for (size_t i = 0; i < 3; ++i) {
      axis[i] /= norm;
    }
  }
  const double determinant = out[0] * (out[4] * out[8] - out[5] * out[7]) -
                             out[3] * (out[1] * out[8] - out[2] * out[7]) +
                             out[6] * (out[1] * out[5] - out[2] * out[4]);
  if (determinant < 0) {
    for (size_t i = 6; i < 9; ++i) {
      out[i] = -out[i];
    }
  }
  rigid = true;
  for (size_t i = 0; i < 9; ++i) {
    rigid = rigid && std::abs(out[i] - m[i]) < kTolerance;
  }
  return out;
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

std::optional<PJ::sdk::Image> makeImage(const ImageFormat& format, PJ::Span<const uint8_t> pixels) {
  auto encoding = imageEncoding(format);
  if (!encoding || format.width == 0 || format.height == 0) {
    return std::nullopt;
  }
  uint64_t pixel_size = 1;
  if (*encoding == "mono16") {
    pixel_size = 2;
  } else if (*encoding == "rgb8" || *encoding == "bgr8") {
    pixel_size = 3;
  } else if (*encoding == "rgba8" || *encoding == "bgra8") {
    pixel_size = 4;
  }
  const uint64_t row_step = pixel_size * format.width;
  if (row_step > std::numeric_limits<uint32_t>::max() || pixels.size() / row_step < format.height) {
    return std::nullopt;
  }
  PJ::sdk::Image image;
  image.width = format.width;
  image.height = format.height;
  image.encoding = std::move(*encoding);
  image.row_step = static_cast<uint32_t>(row_step);
  image.data = pixels;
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
  return channel != 0 && count != 0 && size / channel >= count;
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
  const double units_per_meter = meter && *meter > 0 ? *meter : (is_float ? 1.0 : 1000.0);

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

std::optional<PJ::sdk::PointCloud> makePointCloud(
    const ComponentColumn* positions, int64_t row, const ComponentColumn* colors, int64_t colors_row,
    std::vector<uint8_t>& storage) {
  if (positions == nullptr || positions->data->IsNull(row) ||
      positions->data->value_type()->id() != arrow::Type::FIXED_SIZE_LIST) {
    return std::nullopt;
  }
  const auto& points = static_cast<const arrow::FixedSizeListArray&>(*positions->data->values());
  if (points.list_type()->list_size() != 3 || points.value_type()->id() != arrow::Type::FLOAT) {
    return std::nullopt;
  }
  const float* xyz = static_cast<const arrow::FloatArray&>(*points.values()).raw_values();

  const uint32_t* rgba = nullptr;
  int64_t color_count = 0;
  if (colors != nullptr && colors->data->value_type()->id() == arrow::Type::UINT32) {
    color_count = colors->count(colors_row);
    rgba = static_cast<const arrow::UInt32Array&>(*colors->data->values()).raw_values() +
           (color_count > 0 ? colors->data->value_offset(colors_row) : 0);
  }

  using Datatype = PJ::sdk::PointField::Datatype;
  PJ::sdk::PointCloud cloud;
  cloud.fields = {{"x", 0, Datatype::kFloat32, 1}, {"y", 4, Datatype::kFloat32, 1}, {"z", 8, Datatype::kFloat32, 1}};
  cloud.point_step = 12;
  if (color_count > 0) {
    cloud.fields.push_back({"rgba", 12, Datatype::kUint32, 1});
    cloud.point_step = 16;
  }
  const int64_t count = positions->count(row);
  const int64_t first = positions->data->value_offset(row);
  storage.resize(static_cast<size_t>(count) * cloud.point_step);
  uint8_t* out = storage.data();
  for (int64_t i = 0; i < count; ++i, out += cloud.point_step) {
    std::memcpy(out, xyz + (first + i + points.offset()) * 3, 12);
    if (color_count > 0) {
      // Rerun stores 0xRRGGBBAA, PlotJuggler reads r, g, b, a bytes. A short color list repeats its last entry.
      const uint32_t color = rgba[std::min(i, color_count - 1)];
      for (unsigned channel = 0; channel < 4; ++channel) {
        out[12 + channel] = static_cast<uint8_t>(color >> (24U - 8U * channel));
      }
    }
  }
  cloud.width = static_cast<uint32_t>(count);
  cloud.height = 1;
  cloud.row_step = static_cast<uint32_t>(storage.size());
  cloud.data = PJ::Span<const uint8_t>(storage.data(), storage.size());
  return cloud;
}

std::optional<RowTransform> readTransform(const Chunk& chunk, int64_t row) {
  const bool logged = std::any_of(chunk.components.begin(), chunk.components.end(), [&](const ComponentColumn& c) {
    // Rerun up to 0.27 kept the length of the drawn axes here.
    return c.name.rfind("Transform3D:", 0) == 0 && c.name != "Transform3D:axis_length" && !c.data->IsNull(row);
  });
  if (!logged) {
    return std::nullopt;
  }
  const auto column = [&](const char* field) { return chunk.component(std::string("Transform3D:") + field); };

  // Rerun composes translation * axis-angle * quaternion * scale * mat3x3.
  Matrix3 linear = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  if (const auto v = readVector<4>(column("rotation_axis_angle"), row)) {
    const double norm = std::sqrt((*v)[0] * (*v)[0] + (*v)[1] * (*v)[1] + (*v)[2] * (*v)[2]);
    const double s = std::sin((*v)[3] / 2);
    if (norm > 1e-9) {
      const auto q = normalized({(*v)[0] / norm * s, (*v)[1] / norm * s, (*v)[2] / norm * s, std::cos((*v)[3] / 2)});
      if (!q) {
        return std::nullopt;
      }
      linear = toMatrix(*q);
    } else if ((*v)[3] != 0) {
      return std::nullopt;
    }
  }
  if (const auto v = readVector<4>(column("quaternion"), row)) {
    const auto q = normalized({(*v)[0], (*v)[1], (*v)[2], (*v)[3]});
    if (!q) {
      return std::nullopt;
    }
    linear = multiply(linear, toMatrix(*q));
  }
  if (const auto v = readVector<3>(column("scale"), row)) {
    linear = multiply(linear, {(*v)[0], 0, 0, 0, (*v)[1], 0, 0, 0, (*v)[2]});
  }
  if (const auto v = readVector<9>(column("mat3x3"), row)) {
    linear = multiply(linear, *v);
  }

  bool rigid = true;
  const auto rotation = orthonormalize(linear, rigid);
  if (!rotation) {
    return std::nullopt;
  }
  RowTransform out;
  out.lost_scale = !rigid;
  out.rotation = toQuaternion(*rotation);
  if (const auto v = readVector<3>(column("translation"), row)) {
    out.translation = {(*v)[0], (*v)[1], (*v)[2]};
  }
  constexpr double kChildFromParent = 2;
  if (readNumber(column("relation"), row) == kChildFromParent) {
    const Matrix3& r = *rotation;
    const auto t = out.translation;
    out.translation = {
        -(r[0] * t.x + r[1] * t.y + r[2] * t.z), -(r[3] * t.x + r[4] * t.y + r[5] * t.z),
        -(r[6] * t.x + r[7] * t.y + r[8] * t.z)};
    out.rotation = {-out.rotation.x, -out.rotation.y, -out.rotation.z, out.rotation.w};
  }
  out.parent_frame = readString(column("parent_frame"), row);
  out.child_frame = readString(column("child_frame"), row);
  return out;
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
