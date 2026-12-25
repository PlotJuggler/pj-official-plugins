// SPDX-License-Identifier: MIT
#include "object_convert.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <initializer_list>
#include <memory>

namespace pj_rerun {
namespace {

/// A component column with one row holding one instance: a fixed-size list of floats.
ComponentColumn vectorColumn(const std::string& name, std::initializer_list<float> values) {
  auto floats = std::make_shared<arrow::FloatBuilder>();
  auto vectors = std::make_shared<arrow::FixedSizeListBuilder>(
      arrow::default_memory_pool(), floats, static_cast<int32_t>(values.size()));
  arrow::ListBuilder rows(arrow::default_memory_pool(), vectors);
  EXPECT_TRUE(rows.Append().ok());
  EXPECT_TRUE(vectors->Append().ok());
  for (const float value : values) {
    EXPECT_TRUE(floats->Append(value).ok());
  }
  return {name, "", std::static_pointer_cast<arrow::ListArray>(rows.Finish().ValueOrDie())};
}

ComponentColumn byteColumn(const std::string& name, uint8_t value) {
  auto bytes = std::make_shared<arrow::UInt8Builder>();
  arrow::ListBuilder rows(arrow::default_memory_pool(), bytes);
  EXPECT_TRUE(rows.Append().ok());
  EXPECT_TRUE(bytes->Append(value).ok());
  return {name, "", std::static_pointer_cast<arrow::ListArray>(rows.Finish().ValueOrDie())};
}

std::optional<RowTransform> transformOf(std::vector<ComponentColumn> components) {
  Chunk chunk;
  chunk.rows = 1;
  chunk.components = std::move(components);
  return readTransform(chunk, 0);
}

TEST(ReadTransformTest, MatrixIsColumnMajor) {
  // 90 degrees around z sends x to y: the first column is (0, 1, 0).
  const auto t = transformOf({vectorColumn("Transform3D:mat3x3", {0, 1, 0, -1, 0, 0, 0, 0, 1})});
  ASSERT_TRUE(t);
  EXPECT_FALSE(t->lost_scale);
  EXPECT_NEAR(t->rotation.z, std::sqrt(0.5), 1e-6);
  EXPECT_NEAR(t->rotation.w, std::sqrt(0.5), 1e-6);
}

TEST(ReadTransformTest, ScaleIsReportedAsLost) {
  const auto t =
      transformOf({vectorColumn("Transform3D:scale", {2, 2, 2}), vectorColumn("Transform3D:quaternion", {1, 0, 0, 0})});
  ASSERT_TRUE(t);
  EXPECT_TRUE(t->lost_scale);
  EXPECT_NEAR(std::abs(t->rotation.x), 1.0, 1e-6);
}

TEST(ReadTransformTest, ChildFromParentIsInverted) {
  const float half = std::sqrt(0.5F);
  const auto t = transformOf(
      {vectorColumn("Transform3D:translation", {1, 2, 3}), vectorColumn("Transform3D:quaternion", {0, 0, half, half}),
       byteColumn("Transform3D:relation", 2)});
  ASSERT_TRUE(t);
  // -R^T * (1, 2, 3), with R 90 degrees around z.
  EXPECT_NEAR(t->translation.x, -2, 1e-6);
  EXPECT_NEAR(t->translation.y, 1, 1e-6);
  EXPECT_NEAR(t->translation.z, -3, 1e-6);
  EXPECT_NEAR(t->rotation.z, -std::sqrt(0.5), 1e-6);
}

// Rerun shows nothing below such a transform.
TEST(ReadTransformTest, InvalidRotationIsNoTransform) {
  EXPECT_FALSE(transformOf({vectorColumn("Transform3D:quaternion", {0, 0, 0, 0})}));
  EXPECT_FALSE(transformOf({vectorColumn("Transform3D:mat3x3", {0, 0, 0, 0, 0, 0, 0, 0, 0})}));
  EXPECT_FALSE(transformOf({}));
}

TEST(ImageTest, BufferSmallerThanTheFormatIsRejected) {
  const std::vector<uint8_t> pixels(6 * 4 * 3);
  ImageFormat format{.width = 6, .height = 4, .color_model = 2, .channel_datatype = 6};
  EXPECT_TRUE(makeImage(format, PJ::Span<const uint8_t>(pixels.data(), pixels.size())));
  EXPECT_FALSE(makeImage(format, PJ::Span<const uint8_t>(pixels.data(), pixels.size() - 1)));
  format.width = 0xFFFFFFFF;
  format.height = 0xFFFFFFFF;
  EXPECT_FALSE(makeImage(format, PJ::Span<const uint8_t>(pixels.data(), pixels.size())));
}

TEST(DepthImageTest, SupportIsKnownWithoutConverting) {
  ImageFormat format{.width = 2, .height = 2, .channel_datatype = 35};  // F64
  EXPECT_TRUE(isDepthSupported(format, 32));
  EXPECT_FALSE(isDepthSupported(format, 31));
  format.channel_datatype = 99;
  EXPECT_FALSE(isDepthSupported(format, 32));
  EXPECT_FALSE(isDepthSupported({.width = 0, .height = 2, .channel_datatype = 6}, 32));
}

TEST(DepthImageTest, UnitsAreConvertedToMeters) {
  // Half floats 1.0 and 2.0, four units per meter.
  const uint8_t half_floats[] = {0x00, 0x3C, 0x00, 0x40};
  std::vector<uint8_t> storage;
  const auto depth = makeDepthImage(
      {.width = 2, .height = 1, .color_model = 0, .channel_datatype = 33}, 4.0, PJ::Span<const uint8_t>(half_floats, 4),
      storage);
  ASSERT_TRUE(depth);
  EXPECT_EQ(depth->encoding, "32FC1");
  float meters[2];
  ASSERT_EQ(depth->data.size(), sizeof(meters));
  std::memcpy(meters, depth->data.data(), sizeof(meters));
  EXPECT_FLOAT_EQ(meters[0], 0.25F);
  EXPECT_FLOAT_EQ(meters[1], 0.5F);
}

}  // namespace
}  // namespace pj_rerun
