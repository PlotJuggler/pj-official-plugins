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

std::optional<RowTransform> transformOf(const std::vector<ComponentColumn>& components) {
  ComponentRows rows;
  for (const auto& component : components) {
    rows[component.name] = {&component, 0};
  }
  return readTransform(rows);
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

  const auto scaled = transformOf(
      {vectorColumn("Transform3D:translation", {1, 2, 3}), vectorColumn("Transform3D:quaternion", {0, 0, half, half}),
       vectorColumn("Transform3D:scale", {2, 4, 5}), byteColumn("Transform3D:relation", 2)});
  ASSERT_TRUE(scaled);
  EXPECT_NEAR(scaled->translation.x, -1, 1e-6);
  EXPECT_NEAR(scaled->translation.y, 0.25, 1e-6);
  EXPECT_NEAR(scaled->translation.z, -0.6, 1e-6);
}

// Rerun shows nothing below such a transform.
TEST(ReadTransformTest, InvalidRotationIsNoTransform) {
  EXPECT_FALSE(transformOf({vectorColumn("Transform3D:quaternion", {0, 0, 0, 0})}));
  EXPECT_FALSE(transformOf({vectorColumn("Transform3D:mat3x3", {0, 0, 0, 0, 0, 0, 0, 0, 0})}));
}

TEST(VideoFormatTest, OnlyKnownCodecs) {
  EXPECT_EQ(videoFormat(0x61766331), "h264");
  EXPECT_EQ(videoFormat(4294967296.0 + 0x61766331), "");
  EXPECT_EQ(videoFormat(NAN), "");
  EXPECT_EQ(videoFormat(std::nullopt), "");
}

TEST(ImageTest, BufferSmallerThanTheFormatIsRejected) {
  const std::vector<uint8_t> pixels(6 * 4 * 3);
  std::vector<uint8_t> storage;
  ImageFormat format{.width = 6, .height = 4, .color_model = 2, .channel_datatype = 6};
  EXPECT_TRUE(makeImage(format, PJ::Span<const uint8_t>(pixels.data(), pixels.size()), storage));
  EXPECT_FALSE(makeImage(format, PJ::Span<const uint8_t>(pixels.data(), pixels.size() - 1), storage));
  format.width = 0xFFFFFFFF;
  format.height = 0xFFFFFFFF;
  EXPECT_FALSE(makeImage(format, PJ::Span<const uint8_t>(pixels.data(), pixels.size()), storage));
}

std::vector<uint8_t> bytesOf(const PJ::sdk::Image& image) {
  return {image.data.begin(), image.data.end()};
}

TEST(ImageTest, YuvBecomesRgb) {
  // Limited range BT.601: gray 126, then white and black; red is (81, 90, 240).
  std::vector<uint8_t> storage;
  const std::vector<uint8_t> nv12 = {81, 81, 235, 16, 81, 81, 126, 126, 90, 240, 128, 128};
  const ImageFormat format{.width = 4, .height = 2, .pixel_format = 26};
  const auto image = makeImage(format, nv12, storage);
  ASSERT_TRUE(image);
  EXPECT_EQ(image->encoding, "rgb8");
  EXPECT_EQ(image->row_step, 12U);
  EXPECT_EQ(bytesOf(*image), (std::vector<uint8_t>{254, 0, 0, 254, 0, 0, 255, 255, 255, 0,   0,   0,
                                                   254, 0, 0, 254, 0, 0, 128, 128, 128, 128, 128, 128}));
  EXPECT_FALSE(isImageSupported(format, nv12.size() - 1));
  EXPECT_FALSE(isImageSupported({.width = 4, .height = 1, .pixel_format = 26}, 100));

  // The second row of U V colors the last two rows of pixels.
  std::vector<uint8_t> tall(16, 81);
  tall.insert(tall.end(), {128, 128, 128, 128, 128, 128, 90, 240});
  const auto two_chroma_rows = makeImage({.width = 4, .height = 4, .pixel_format = 26}, tall, storage);
  ASSERT_TRUE(two_chroma_rows);
  const std::vector<uint8_t> gray_gray_red = {76, 76, 76, 76, 76, 76, 254, 0, 0, 254, 0, 0};
  const auto rows = bytesOf(*two_chroma_rows);
  EXPECT_EQ(std::vector<uint8_t>(rows.begin(), rows.begin() + 24), std::vector<uint8_t>(24, 76));
  EXPECT_EQ(std::vector<uint8_t>(rows.begin() + 24, rows.begin() + 36), gray_gray_red);
  EXPECT_EQ(std::vector<uint8_t>(rows.begin() + 36, rows.end()), gray_gray_red);

  // A gray pair, then a red one; all gray in the first row.
  const std::vector<uint8_t> yuy2 = {81, 128, 81, 128, 81, 128, 81, 128, 81, 128, 81, 128, 81, 90, 126, 240};
  const ImageFormat packed{.width = 4, .height = 2, .pixel_format = 27};
  const auto pairs = makeImage(packed, yuy2, storage);
  ASSERT_TRUE(pairs);
  std::vector<uint8_t> expected(18, 76);
  expected.insert(expected.end(), {254, 0, 0, 255, 52, 51});
  EXPECT_EQ(bytesOf(*pairs), expected);
  EXPECT_FALSE(isImageSupported(packed, 15));
  EXPECT_FALSE(isImageSupported({.width = 3, .height = 1, .pixel_format = 27}, 100));
}

TEST(SegmentationTest, IdsTakeTheColorOfTheirClass) {
  const ClassTable classes = {{1, {PJ::sdk::ColorRGBA{1, 2, 3, 4}, ""}}, {300, {PJ::sdk::ColorRGBA{5, 6, 7, 8}, ""}}};
  const std::vector<uint16_t> ids = {0, 1, 300, 301};
  const PJ::Span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(ids.data()), 8);
  std::vector<uint8_t> storage;
  const ImageFormat format{.width = 2, .height = 2, .channel_datatype = 8};
  const auto image = makeSegmentationImage(format, classes, bytes, storage);
  ASSERT_TRUE(image);
  EXPECT_EQ(image->encoding, "rgba8");
  EXPECT_EQ(image->row_step, 8U);
  const auto other = automaticColor(301);
  EXPECT_EQ(
      bytesOf(*image), (std::vector<uint8_t>{0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, other.r, other.g, other.b, 255}));
  EXPECT_FALSE(makeSegmentationImage(format, classes, bytes.first(7), storage));
  EXPECT_FALSE(isSegmentationSupported({.width = 2, .height = 2, .channel_datatype = 33}, 100));
}

TEST(EncodedDepthTest, OnlyMillimetersInGray16Png) {
  // The header of a 2 x 1 image.
  std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I',
                              'H',  'D', 'R', 0,   0,  0,  2,  0,  0, 0, 1, 16, 0};
  const auto depth = makeEncodedDepthImage(1000.0, png);
  ASSERT_TRUE(depth);
  EXPECT_EQ(depth->encoding, "compressedDepth");
  EXPECT_EQ(depth->width, 2U);
  EXPECT_EQ(depth->height, 1U);
  EXPECT_EQ(depth->data.size(), png.size());
  EXPECT_TRUE(makeEncodedDepthImage(std::nullopt, png));
  EXPECT_FALSE(makeEncodedDepthImage(1.0, png));
  png[24] = 8;
  EXPECT_FALSE(makeEncodedDepthImage(1000.0, png));
  png.resize(24);
  EXPECT_FALSE(makeEncodedDepthImage(1000.0, png));
}

TEST(DepthImageTest, SupportIsKnownWithoutConverting) {
  ImageFormat format{.width = 2, .height = 2, .channel_datatype = 35};  // F64
  EXPECT_TRUE(isDepthSupported(format, 32));
  EXPECT_FALSE(isDepthSupported(format, 31));
  format.channel_datatype = 99;
  EXPECT_FALSE(isDepthSupported(format, 32));
  EXPECT_FALSE(isDepthSupported({.width = 0, .height = 2, .channel_datatype = 6}, 32));
  // A row in meters would not fit its 32-bit size.
  EXPECT_FALSE(isDepthSupported({.width = 1U << 30U, .height = 1, .channel_datatype = 6}, size_t{1} << 30U));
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

  const auto no_unit = makeDepthImage(
      {.width = 2, .height = 1, .channel_datatype = 33}, INFINITY, PJ::Span<const uint8_t>(half_floats, 4), storage);
  ASSERT_TRUE(no_unit);
  std::memcpy(meters, no_unit->data.data(), sizeof(meters));
  EXPECT_FLOAT_EQ(meters[0], 1.0F);
}

}  // namespace
}  // namespace pj_rerun
