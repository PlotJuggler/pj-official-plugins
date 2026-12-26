// SPDX-License-Identifier: MIT
#include "cloud_convert.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>

#include "logged.hpp"

namespace pj_rerun {
namespace {

using Xyz = std::array<float, 3>;

class LoggedCloud : public Logged<LoggedCloud> {
 public:
  [[nodiscard]] std::optional<PJ::sdk::PointCloud> cloud(
      const ClassTable& classes = {}, const CloudFields& always = {}) {
    return makePointCloud(rows(), classes, storage_, always);
  }

 private:
  std::vector<uint8_t> storage_;
};

template <typename T>
T at(const PJ::sdk::PointCloud& cloud, size_t point, size_t offset) {
  T out{};
  EXPECT_LE(point * cloud.point_step + offset + sizeof(T), cloud.data.size());
  std::memcpy(&out, cloud.data.data() + point * cloud.point_step + offset, sizeof(T));
  return out;
}

TEST(CloudConvertTest, ExtraFieldsAndClassColors) {
  LoggedCloud logged;
  logged.add("Points3D:positions", 3, {1, 2, 3, 4, 5, 6});
  const auto plain = logged.cloud();
  ASSERT_TRUE(plain);
  EXPECT_EQ(plain->point_step, 12U);
  EXPECT_EQ(logged.cloud({}, {.rgba = true, .radius = true, .class_id = true})->point_step, 22U);

  logged.add("Points3D:radii", 1, {0.5F}).add<arrow::UInt16Builder>("Points3D:class_ids", 1, {7, 8});
  const auto cloud = logged.cloud({{7, {PJ::sdk::ColorRGBA{1, 2, 3, 255}, ""}}});
  ASSERT_TRUE(cloud);
  ASSERT_EQ(cloud->fields.size(), 6U);
  EXPECT_EQ(cloud->fields[3].name, "rgba");
  EXPECT_EQ(cloud->fields[4].name, "radius");
  EXPECT_EQ(cloud->fields[5].name, "class_id");
  EXPECT_EQ(cloud->width, 2U);
  EXPECT_EQ(at<Xyz>(*cloud, 1, 0), (Xyz{4, 5, 6}));
  EXPECT_EQ((at<std::array<uint8_t, 4>>(*cloud, 0, 12)), (std::array<uint8_t, 4>{1, 2, 3, 255}));
  const auto automatic = automaticColor(8);
  EXPECT_EQ(at<uint8_t>(*cloud, 1, 12), automatic.r);
  EXPECT_EQ(at<float>(*cloud, 1, 16), 0.5F);
  EXPECT_EQ(at<uint16_t>(*cloud, 1, 20), 8);
}

TEST(CloudConvertTest, InstancePoseMovesThePoints) {
  LoggedCloud logged;
  logged.add("Points3D:positions", 3, {1, 0, 0})
      .add("InstancePoses3D:translations", 3, {0, 0, 5})
      .add("InstancePoses3D:scales", 3, {2, 2, 2});
  EXPECT_EQ(at<Xyz>(*logged.cloud(), 0, 0), (Xyz{2, 0, 5}));
  logged.add("InstancePoses3D:quaternions", 4, {0, 0, 0, 0});
  const auto hidden = logged.cloud();
  ASSERT_TRUE(hidden);
  EXPECT_EQ(hidden->width, 0U);
}

TEST(CloudConvertTest, AutomaticColorsDiffer) {
  EXPECT_EQ(automaticColor(5), automaticColor(5));
  for (uint16_t id = 0; id < 20; ++id) {
    EXPECT_FALSE(automaticColor(id) == automaticColor(static_cast<uint16_t>(id + 1))) << id;
    EXPECT_EQ(automaticColor(id).a, 255);
  }
}

constexpr Pinhole kCamera{.focal_length = {100, 110}, .principal_point = {3, 2}};

std::optional<PJ::sdk::PointCloud> cloudOf(
    const std::vector<uint16_t>& pixels, const ImageFormat& format, const Pinhole& camera,
    std::vector<uint8_t>& storage) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(pixels.data());
  return makeDepthCloud(format, std::nullopt, PJ::Span<const uint8_t>(bytes, pixels.size() * 2), camera, storage);
}

TEST(CloudConvertTest, DepthIsProjectedInTheFrameOfTheCamera) {
  const ImageFormat format{.width = 6, .height = 4, .channel_datatype = 8};  // U16
  std::vector<uint16_t> pixels(24, 1000);
  pixels[0] = 0;
  std::vector<uint8_t> storage;
  const auto cloud = cloudOf(pixels, format, kCamera, storage);
  ASSERT_TRUE(cloud);
  EXPECT_EQ(cloud->width, 23U);
  // Pixels (3, 2) and (4, 2), less the one without a depth.
  EXPECT_EQ(at<Xyz>(*cloud, 14, 0), (Xyz{0, 0, 1}));
  EXPECT_EQ(at<Xyz>(*cloud, 15, 0), (Xyz{0.01F, 0, 1}));
  EXPECT_FALSE(cloudOf(std::vector<uint16_t>(23), format, kCamera, storage));

  Pinhole forward_left_up = kCamera;
  forward_left_up.axes = {ViewDir::kForward, ViewDir::kLeft, ViewDir::kUp};
  EXPECT_EQ(at<Xyz>(*cloudOf(pixels, format, forward_left_up, storage), 15, 0), (Xyz{1, -0.01F, 0}));

  // Calibrated at twice the size of the image.
  Pinhole larger{.focal_length = {200, 220}, .principal_point = {6, 4}, .resolution = {{12, 8}}};
  EXPECT_EQ(at<Xyz>(*cloudOf(pixels, format, larger, storage), 15, 0), (Xyz{0.01F, 0, 1}));
}

TEST(CloudConvertTest, DepthThatIsNoNumberIsLeftOut) {
  const std::vector<float> meters = {NAN, INFINITY, -1, 0, 2};
  std::vector<uint8_t> storage;
  const auto cloud = makeDepthCloud(
      {.width = 5, .height = 1, .channel_datatype = 34}, std::nullopt,
      PJ::Span<const uint8_t>(reinterpret_cast<const uint8_t*>(meters.data()), 20), kCamera, storage);
  ASSERT_TRUE(cloud);
  EXPECT_EQ(cloud->width, 1U);
  EXPECT_EQ(at<float>(*cloud, 0, 8), 2.0F);
}

std::optional<Pinhole> pinholeOf(
    const std::vector<float>& matrix, const std::vector<uint8_t>& axes, const std::vector<float>& resolution = {}) {
  LoggedCloud logged;
  logged.add("Pinhole:image_from_camera", 9, matrix)
      .add<arrow::UInt8Builder>("Pinhole:camera_xyz", 3, axes)
      .add("Pinhole:resolution", 2, resolution);
  return readPinhole(logged.rows());
}

TEST(CloudConvertTest, PinholeIsChecked) {
  const std::vector<float> matrix = {100, 0, 0, 0, 110, 0, 3, 2, 1};
  EXPECT_EQ(pinholeOf(matrix, {}), kCamera);
  EXPECT_EQ(pinholeOf(matrix, {}, {INFINITY, 4}), kCamera);
  const auto turned = pinholeOf(matrix, {5, 4, 1});
  ASSERT_TRUE(turned);
  EXPECT_EQ(turned->axes, (std::array<ViewDir, 3>{ViewDir::kForward, ViewDir::kLeft, ViewDir::kUp}));
  EXPECT_FALSE(pinholeOf(matrix, {5, 6, 1}));  // forward and back
  EXPECT_FALSE(pinholeOf(matrix, {5, 4, 7}));
  EXPECT_FALSE(pinholeOf({0, 0, 0, 0, 110, 0, 3, 2, 1}, {}));
}

}  // namespace
}  // namespace pj_rerun
