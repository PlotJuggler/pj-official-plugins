// SPDX-License-Identifier: MIT
// Drives the built plugin end to end on recordings written by test_data/generate.py.
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <pj_base/builtin/frame_transforms_codec.hpp>
#include <pj_base/builtin/image_annotations_codec.hpp>
#include <pj_base/builtin/image_codec.hpp>
#include <pj_base/builtin/log_codec.hpp>
#include <pj_base/builtin/point_cloud_codec.hpp>
#include <pj_base/builtin/scene_entities_codec.hpp>
#include <pj_base/builtin/video_frame_codec.hpp>
#include <set>

#include "recording_host.hpp"

namespace {

constexpr int64_t kStart = 1'700'000'000'000'000'000;
constexpr int64_t kStep = 100'000'000;
constexpr int kRows = 10;

std::string dataFile(const std::string& name) {
  return std::string(RERUN_TEST_DATA_DIR) + "/" + name;
}

std::string config(const std::string& file, const std::string& timeline = {}) {
  return nlohmann::json{{"filepath", file}, {"timeline", timeline}}.dump();
}

RecordingHost::Samples ramp(double slope, double offset = 0) {
  RecordingHost::Samples out;
  for (int i = 0; i < kRows; ++i) {
    out.emplace_back(kStart + i * kStep, slope * i + offset);
  }
  return out;
}

class RerunSceneTest : public ::testing::TestWithParam<const char*> {
 protected:
  void SetUp() override {
    const auto error = host.import(config(dataFile(std::string("scene_") + GetParam() + ".rrd")));
    ASSERT_EQ(error, "");
  }

  [[nodiscard]] const std::vector<RecordingHost::Entry>& entries(const std::string& topic, const std::string& type) {
    const auto& found = host.object_topics[topic];
    EXPECT_NE(found.type.find(type), std::string::npos) << topic << " is '" << found.type << "'";
    return found.entries;
  }

  RecordingHost host;
};

TEST_P(RerunSceneTest, ScalarsKeepValuesAndTimes) {
  EXPECT_EQ(host.series["/robot/speed|scalars"], ramp(0.5));
  // Named by the SeriesLines logged with them.
  EXPECT_EQ(host.series["/robot/wheels|left"], ramp(1));
  EXPECT_EQ(host.series["/robot/wheels|right"], ramp(2));
  // Static: one sample at the start.
  EXPECT_EQ(host.series["/robot/mass|scalars"], (RecordingHost::Samples{{kStart, 12.5}}));
  EXPECT_EQ(host.series["/custom|count"], ramp(1));
  EXPECT_EQ(host.series["/custom|label"].size(), static_cast<size_t>(kRows));
}

TEST_P(RerunSceneTest, ComponentsOfOtherArchetypesArePlotted) {
  EXPECT_EQ(host.series["/robot|Transform3D/translation/x"], ramp(1));
  EXPECT_EQ(host.series["/robot|Transform3D/translation/z"], ramp(0, 1));
  EXPECT_EQ(host.series["/robot/arm|Transform3D/scale/x"], ramp(0, 2));
  for (const auto& [name, samples] : host.series) {
    EXPECT_EQ(name.find("Image"), std::string::npos) << name;
    EXPECT_EQ(name.find("Points3D"), std::string::npos) << name;
    EXPECT_EQ(name.find("Boxes2D"), std::string::npos) << name;
    EXPECT_EQ(name.find("SeriesLines"), std::string::npos) << name;
  }
}

TEST_P(RerunSceneTest, TransformsLinkTheEntityTree) {
  const auto& robot = entries("/robot/tf", "kFrameTransforms");
  ASSERT_EQ(robot.size(), static_cast<size_t>(kRows));
  const auto bytes = robot[4].fetch();
  const auto moved = PJ::deserializeFrameTransforms(bytes.data(), bytes.size());
  ASSERT_TRUE(moved);
  ASSERT_EQ(moved->transforms.size(), 1U);
  EXPECT_EQ(moved->transforms[0].timestamp_ns, kStart + 4 * kStep);
  EXPECT_EQ(moved->transforms[0].parent_frame_id, "/");
  EXPECT_EQ(moved->transforms[0].child_frame_id, "/robot");
  EXPECT_EQ(moved->transforms[0].translation.x, 4);
  EXPECT_NEAR(moved->transforms[0].rotation.z, std::sqrt(0.5), 1e-6);

  const auto& lidar = entries("/robot/lidar/tf", "kFrameTransforms");
  ASSERT_EQ(lidar.size(), 1U);
  const auto mount_bytes = lidar[0].fetch();
  const auto mount = PJ::deserializeFrameTransforms(mount_bytes.data(), mount_bytes.size());
  ASSERT_TRUE(mount);
  EXPECT_EQ(mount->transforms[0].timestamp_ns, kStart);
  EXPECT_EQ(mount->transforms[0].parent_frame_id, "/robot");
  EXPECT_EQ(mount->transforms[0].translation.z, 0.5);

  // Entities without a transform sit on their parent, and none gets a second parent.
  const auto& tree = entries("/_entity_tree", "kFrameTransforms");
  ASSERT_EQ(tree.size(), 1U);
  const auto tree_bytes = tree[0].fetch();
  const auto links = PJ::deserializeFrameTransforms(tree_bytes.data(), tree_bytes.size());
  ASSERT_TRUE(links);
  std::set<std::pair<std::string, std::string>> edges;
  for (const auto& link : links->transforms) {
    EXPECT_EQ(link.timestamp_ns, kStart);
    edges.emplace(link.parent_frame_id, link.child_frame_id);
  }
  EXPECT_EQ(edges.count({"/robot/lidar", "/robot/lidar/points"}), 1U);
  EXPECT_EQ(edges.count({"/robot/cam", "/robot/cam/depth"}), 1U);
  EXPECT_EQ(edges.count({"/", "/robot"}), 0U);
  EXPECT_EQ(edges.count({"/robot", "/robot/lidar"}), 0U);

  EXPECT_TRUE(host.reported("/robot/arm also scale"));
  const auto arm_bytes = entries("/robot/arm/tf", "kFrameTransforms").at(0).fetch();
  const auto arm = PJ::deserializeFrameTransforms(arm_bytes.data(), arm_bytes.size());
  ASSERT_TRUE(arm);
  EXPECT_NEAR(arm->transforms[0].rotation.z, std::sqrt(0.5), 1e-6);
  EXPECT_NEAR(arm->transforms[0].rotation.w, std::sqrt(0.5), 1e-6);
  // Its static transform hides the ones logged over time.
  EXPECT_EQ(entries("/robot/fixed/tf", "kFrameTransforms").size(), 1U);
}

TEST_P(RerunSceneTest, PointClouds) {
  const auto& clouds = entries("/robot/lidar/points", "kPointCloud");
  ASSERT_EQ(clouds.size(), static_cast<size_t>(kRows));
  const auto bytes = clouds[7].fetch();
  const auto cloud = PJ::deserializePointCloud(bytes.data(), bytes.size());
  ASSERT_TRUE(cloud);
  EXPECT_EQ(clouds[7].time, kStart + 7 * kStep);
  // PlotJuggler places an unstamped cloud with the transforms at the cursor, as Rerun does.
  EXPECT_EQ(cloud->timestamp_ns, 0);
  EXPECT_EQ(cloud->frame_id, "/robot/lidar/points");
  EXPECT_EQ(cloud->width, 3U);
  ASSERT_EQ(cloud->data.size(), 3U * 16U);
  float y = 0;
  std::memcpy(&y, cloud->data.data() + 16 + 4, sizeof(y));
  EXPECT_EQ(y, 7.0F);
  // The third point repeats the second color.
  for (const size_t point : {1U, 2U}) {
    const uint8_t* rgba = cloud->data.data() + point * 16 + 12;
    EXPECT_EQ(std::vector<uint8_t>(rgba, rgba + 4), (std::vector<uint8_t>{0, 255, 0, 128}));
  }
}

TEST_P(RerunSceneTest, Images) {
  // PlotJuggler reads the topic as PJ.Image, rather than bare JPEG files, only with this key.
  EXPECT_NE(host.object_topics["/robot/cam/rgb"].type.find(R"("image_codec":"pj_image_v1")"), std::string::npos)
      << host.object_topics["/robot/cam/rgb"].type;
  const auto& raw = entries("/robot/cam/rgb", "kImage");
  ASSERT_EQ(raw.size(), static_cast<size_t>(kRows));
  const auto raw_bytes = raw[9].fetch();
  const auto image = PJ::deserializeImage(raw_bytes.data(), raw_bytes.size());
  ASSERT_TRUE(image);
  EXPECT_EQ(image->encoding, "rgb8");
  EXPECT_EQ(image->width, 6U);
  EXPECT_EQ(image->height, 4U);
  ASSERT_EQ(image->data.size(), 72U);
  EXPECT_EQ(image->data.data()[69], 9);
  EXPECT_EQ(image->data.data()[70], 100);

  const auto& encoded = entries("/robot/cam/jpg", "kImage");
  ASSERT_EQ(encoded.size(), static_cast<size_t>(kRows));
  const auto encoded_bytes = encoded[0].fetch();
  const auto jpeg = PJ::deserializeImage(encoded_bytes.data(), encoded_bytes.size());
  ASSERT_TRUE(jpeg);
  EXPECT_EQ(jpeg->encoding, "jpeg");
  EXPECT_EQ(jpeg->data.data()[0], 0xFF);
}

TEST_P(RerunSceneTest, DepthImagesAreImagesWithADepthEncoding) {
  const auto& millimeters = entries("/robot/cam/depth", "kImage");
  ASSERT_EQ(millimeters.size(), static_cast<size_t>(kRows));
  const auto bytes = millimeters[5].fetch();
  const auto depth = PJ::deserializeImage(bytes.data(), bytes.size());
  ASSERT_TRUE(depth);
  EXPECT_EQ(depth->encoding, "16UC1");
  uint16_t value = 0;
  std::memcpy(&value, depth->data.data(), sizeof(value));
  EXPECT_EQ(value, 1005);

  const auto converted_bytes = entries("/robot/cam/depth_f64", "kImage").at(5).fetch();
  const auto converted = PJ::deserializeImage(converted_bytes.data(), converted_bytes.size());
  ASSERT_TRUE(converted);
  EXPECT_EQ(converted->encoding, "32FC1");
  float meters = 0;
  std::memcpy(&meters, converted->data.data(), sizeof(meters));
  EXPECT_EQ(meters, 5.0F);
}

TEST_P(RerunSceneTest, Logs) {
  const auto& logs = entries("/events", "kLog");
  ASSERT_EQ(logs.size(), static_cast<size_t>(kRows));
  const auto bytes = logs[2].fetch();
  const auto log = PJ::deserializeLog(bytes.data(), bytes.size());
  ASSERT_TRUE(log);
  EXPECT_EQ(log->message, "message 2");
  EXPECT_EQ(log->level, PJ::sdk::Log::Level::kWarning);
  EXPECT_EQ(log->timestamp_ns, kStart + 2 * kStep);
}

TEST_P(RerunSceneTest, Video) {
  if (std::string(GetParam()) == "0.23.4") {
    GTEST_SKIP() << "Rerun 0.23 has no VideoStream";
  }
  const auto& frames = entries("/robot/video", "VideoFrame");
  ASSERT_EQ(frames.size(), static_cast<size_t>(kRows));
  const auto bytes = frames[3].fetch();
  const auto frame = PJ::deserializeVideoFrame(bytes.data(), bytes.size());
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->format, "h264");
  EXPECT_EQ(
      std::vector<uint8_t>(frame->data.data(), frame->data.data() + frame->data.size()),
      (std::vector<uint8_t>{0, 0, 0, 1, 0x65, 3}));
}

TEST_P(RerunSceneTest, NamedFrames) {
  if (std::string(GetParam()) == "0.23.4") {
    GTEST_SKIP() << "Rerun 0.23 has no named frames";
  }
  const auto tf_bytes = entries("/named/tf/tf", "kFrameTransforms").at(0).fetch();
  const auto tf = PJ::deserializeFrameTransforms(tf_bytes.data(), tf_bytes.size());
  ASSERT_TRUE(tf);
  EXPECT_EQ(tf->transforms[0].parent_frame_id, "map");
  EXPECT_EQ(tf->transforms[0].child_frame_id, "odom");
  const auto cloud_bytes = entries("/named/points", "kPointCloud").at(0).fetch();
  const auto cloud = PJ::deserializePointCloud(cloud_bytes.data(), cloud_bytes.size());
  ASSERT_TRUE(cloud);
  EXPECT_EQ(cloud->frame_id, "odom");

  // "map" has no parent: it is placed at the root, and "odom", which has one, is not.
  const auto tree_bytes = entries("/_entity_tree", "kFrameTransforms").at(0).fetch();
  const auto tree = PJ::deserializeFrameTransforms(tree_bytes.data(), tree_bytes.size());
  ASSERT_TRUE(tree);
  const auto parentOf = [&](const std::string& child) {
    for (const auto& edge : tree->transforms) {
      if (edge.child_frame_id == child) {
        return edge.parent_frame_id;
      }
    }
    return std::string("none");
  };
  EXPECT_EQ(parentOf("map"), "/");
  EXPECT_EQ(parentOf("odom"), "none");
}

TEST_P(RerunSceneTest, DataOfOtherTimelinesIsReported) {
  EXPECT_EQ(host.series.count("/only_frame|scalars"), 0U);
  EXPECT_TRUE(host.reported("not logged on timeline 'stamp'"));
}

INSTANTIATE_TEST_SUITE_P(
    SdkVersions, RerunSceneTest, ::testing::Values("0.23.4", "0.28.2", "0.47.0"), [](const auto& test) {
      std::string name = test.param;
      std::replace(name.begin(), name.end(), '.', '_');
      return name;
    });

class RerunShapesTest : public ::testing::TestWithParam<const char*> {
 protected:
  void SetUp() override {
    ASSERT_EQ(host.import(config(dataFile(std::string("shapes_") + GetParam() + ".rrd"))), "");
  }

  /// The steps at which an entity changed.
  std::vector<int64_t> steps(const std::string& topic) {
    EXPECT_NE(host.object_topics[topic].type.find("kSceneEntities"), std::string::npos) << topic;
    std::vector<int64_t> out;
    for (const auto& entry : host.object_topics[topic].entries) {
      out.push_back((entry.time - kStart) / kStep);
    }
    return out;
  }
  PJ::sdk::SceneEntity entity(const std::string& topic, size_t entry) {
    const auto bytes = host.object_topics[topic].entries.at(entry).fetch();
    const auto scene = PJ::deserializeSceneEntities(bytes.data(), bytes.size());
    EXPECT_TRUE(scene);
    EXPECT_EQ(scene->entities.size(), 1U);
    const auto& found = scene->entities.at(0);
    EXPECT_EQ(found.id, topic);
    EXPECT_EQ(found.frame_id, topic);
    EXPECT_TRUE(found.frame_locked);
    EXPECT_EQ(found.timestamp_ns, 0);
    return found;
  }

  RecordingHost host;
};

TEST_P(RerunShapesTest, EveryChangeCarriesTheWholeEntity) {
  EXPECT_EQ(steps("/world/boxes"), (std::vector<int64_t>{0, 1, 2}));
  EXPECT_NE(host.object_topics["/world/boxes"].type.find(R"("pj_snapshot":"true")"), std::string::npos);
  const auto boxes = entity("/world/boxes", 0);
  ASSERT_EQ(boxes.lines.size(), 1U);
  ASSERT_EQ(boxes.lines[0].points.size(), 16U);
  EXPECT_NEAR(boxes.lines[0].points[0].x, 12, 1e-5);
  EXPECT_NEAR(boxes.lines[0].points[0].y, -1, 1e-5);
  EXPECT_EQ(boxes.lines[0].colors[8], (PJ::sdk::ColorRGBA{0, 255, 0, 128}));
  // Only the color was logged again.
  const auto recolored = entity("/world/boxes", 1);
  ASSERT_EQ(recolored.lines.size(), 1U);
  EXPECT_EQ(recolored.lines[0].points, boxes.lines[0].points);
  EXPECT_EQ(recolored.lines[0].colors[8], (PJ::sdk::ColorRGBA{0, 0, 255, 255}));
  // No more boxes.
  EXPECT_TRUE(entity("/world/boxes", 2).lines.empty());
}

TEST_P(RerunShapesTest, SolidsAndClassColors) {
  const auto solid = entity("/world/solid", 0);
  ASSERT_EQ(solid.cubes.size(), 1U);
  EXPECT_EQ(solid.cubes[0].size, (PJ::sdk::Vector3{2, 4, 6}));
  EXPECT_EQ(solid.cubes[0].color, (PJ::sdk::ColorRGBA{10, 20, 30, 255}));

  // Several archetypes on one entity are one object.
  const auto& entries = host.object_topics["/world/round"].entries;
  ASSERT_FALSE(entries.empty());
  const auto round = entity("/world/round", entries.size() - 1);
  EXPECT_EQ(round.spheres.size(), 3U);
  if (std::string(GetParam()) != "0.23.4") {  // Rerun 0.23 has no Cylinders3D
    ASSERT_EQ(round.cylinders.size(), 2U);
    EXPECT_EQ(round.cylinders[0].size, (PJ::sdk::Vector3{1, 1, 4}));
    EXPECT_NEAR(round.cylinders[0].pose.orientation.y, std::sqrt(0.5), 1e-6);
  }
}

TEST_P(RerunShapesTest, ArrowsLinesMeshesAndAssets) {
  EXPECT_EQ(entity("/world/arrows", 0).arrows.size(), 3U);
  const auto strips = entity("/world/strips", 0);
  ASSERT_EQ(strips.lines.size(), 2U);
  EXPECT_EQ(strips.lines[1].color, (PJ::sdk::ColorRGBA{9, 8, 7, 255}));

  EXPECT_EQ(steps("/world/mesh"), (std::vector<int64_t>{0, 0, 1}));
  EXPECT_EQ(entity("/world/mesh", 0).triangles.size(), 1U);
  const auto mesh = entity("/world/mesh", 1);
  ASSERT_EQ(mesh.triangles.size(), 2U);
  EXPECT_EQ(mesh.triangles[1].indices.size(), 6U);
  EXPECT_EQ(mesh.triangles[1].colors.size(), 4U);
  EXPECT_EQ(mesh.triangles[1].points[2], (PJ::sdk::Point3{2, 2, 2}));
  const auto turned = entity("/world/mesh", 2);
  if (std::string(GetParam()) == "0.23.4") {  // the translations and scales stay
    ASSERT_EQ(turned.triangles.size(), 2U);
    EXPECT_NEAR(turned.triangles[1].points[1].y, 2, 1e-6);
    EXPECT_NEAR(turned.triangles[1].points[1].z, 2, 1e-6);
    return;
  }
  // Logging a rotation alone resets the translations and scales.
  ASSERT_EQ(turned.triangles.size(), 1U);
  EXPECT_NEAR(turned.triangles[0].points[1].y, 1, 1e-6);
  EXPECT_NEAR(turned.triangles[0].points[1].z, 0, 1e-6);

  const auto asset = entity("/world/asset", 1);
  ASSERT_EQ(asset.models.size(), 1U);
  EXPECT_EQ(asset.models[0].media_type, "model/stl");
  EXPECT_EQ(asset.models[0].data.size(), 134U);
  EXPECT_TRUE(asset.models[0].override_color);
  EXPECT_EQ(asset.models[0].color, (PJ::sdk::ColorRGBA{5, 6, 7, 255}));
  EXPECT_EQ(asset.models[0].pose.position, (PJ::sdk::Vector3{1, 2, 3}));
}

TEST_P(RerunShapesTest, ShapesAreLinkedAndNotPlotted) {
  const auto bytes = host.object_topics["/_entity_tree"].entries.at(0).fetch();
  const auto tree = PJ::deserializeFrameTransforms(bytes.data(), bytes.size());
  ASSERT_TRUE(tree);
  std::set<std::string> children;
  for (const auto& link : tree->transforms) {
    children.insert(link.child_frame_id);
  }
  EXPECT_EQ(children.count("/world"), 1U);
  EXPECT_EQ(children.count("/world/boxes"), 1U);
  EXPECT_EQ(children.count("/world/asset"), 1U);
  EXPECT_TRUE(host.series.empty()) << host.series.begin()->first;
  EXPECT_TRUE(host.reported("Tensor of /tensor is not shown"));
}

INSTANTIATE_TEST_SUITE_P(
    SdkVersions, RerunShapesTest, ::testing::Values("0.23.4", "0.28.2", "0.47.0"), [](const auto& test) {
      std::string name = test.param;
      std::replace(name.begin(), name.end(), '.', '_');
      return name;
    });

class RerunOverlaysTest : public ::testing::TestWithParam<const char*> {
 protected:
  void SetUp() override {
    ASSERT_EQ(host.import(config(dataFile(std::string("overlays_") + GetParam() + ".rrd"))), "");
  }

  /// The steps at which an entity changed, without repetitions.
  std::vector<int64_t> steps(const std::string& topic) {
    std::set<int64_t> out;
    for (const auto& entry : host.object_topics[topic].entries) {
      out.insert((entry.time - kStart) / kStep);
    }
    return {out.begin(), out.end()};
  }
  /// What PlotJuggler shows at a step: the last object until then.
  template <typename Deserialize>
  auto shown(const std::string& topic, int64_t step, Deserialize&& deserialize) {
    std::vector<uint8_t> bytes;
    for (const auto& entry : host.object_topics[topic].entries) {
      if (entry.time <= kStart + step * kStep) {
        bytes = entry.fetch();
      }
    }
    EXPECT_FALSE(bytes.empty()) << topic;
    auto object = deserialize(bytes.data(), bytes.size());
    EXPECT_TRUE(object) << topic;
    return *object;
  }
  auto annotations(const std::string& topic, int64_t step = 0) {
    EXPECT_NE(host.object_topics[topic].type.find("kImageAnnotations"), std::string::npos) << topic;
    return shown(topic, step, PJ::deserializeImageAnnotations);
  }
  static std::array<float, 3> point(const PJ::sdk::PointCloud& cloud, size_t index) {
    std::array<float, 3> out{};
    EXPECT_LE((index + 1) * cloud.point_step, cloud.data.size());
    std::memcpy(out.data(), cloud.data.data() + index * cloud.point_step, sizeof(out));
    return out;
  }

  RecordingHost host;
};

TEST_P(RerunOverlaysTest, ShapesLieOnTheirImage) {
  const auto boxes = annotations("/cam/boxes");
  EXPECT_EQ(boxes.image_topic, "/cam");
  EXPECT_NE(host.object_topics["/cam/boxes"].type.find(R"("pj_snapshot":"true")"), std::string::npos);
  ASSERT_EQ(boxes.points.size(), 2U);
  EXPECT_EQ(boxes.points[0].points[2], (PJ::sdk::Point2{3, 2}));
  EXPECT_EQ(boxes.points[0].color, (PJ::sdk::ColorRGBA{10, 20, 30, 255}));
  ASSERT_EQ(boxes.texts.size(), 2U);
  EXPECT_EQ(boxes.texts[0].text, "mine");
  EXPECT_EQ(annotations("/cam/discs").circles.size(), 2U);
  const auto pose = annotations("/cam/pose");
  EXPECT_EQ(pose.points.at(0).colors.at(0), (PJ::sdk::ColorRGBA{9, 8, 7, 255}));
  EXPECT_EQ(pose.texts.at(1).text, "eye");
  EXPECT_EQ(annotations("/cam/lines").points.size(), 2U);
  EXPECT_EQ(annotations("/cam/arrows").points.size(), 1U);
  // Beside the only image below the camera.
  EXPECT_EQ(annotations("/rig/camera/marks").image_topic, "/rig/camera/depth");
  EXPECT_EQ(annotations("/cleared/below/marks").image_topic, "");
  for (const auto& [name, samples] : host.series) {
    EXPECT_TRUE(name.find("|Pinhole") != std::string::npos || name.find("|GeoPoints") != std::string::npos) << name;
  }
}

TEST_P(RerunOverlaysTest, ConvertedImages) {
  const auto mask = shown("/mask", 0, PJ::deserializeImage);
  EXPECT_EQ(mask.encoding, "rgba8");
  ASSERT_EQ(mask.data.size(), 24U);
  const std::vector<uint8_t> pixels(mask.data.begin(), mask.data.end());
  EXPECT_EQ(
      std::vector<uint8_t>(pixels.begin(), pixels.begin() + 8), (std::vector<uint8_t>{0, 0, 0, 0, 10, 20, 30, 255}));
  EXPECT_EQ(std::vector<uint8_t>(pixels.begin() + 12, pixels.begin() + 16), (std::vector<uint8_t>{1, 2, 3, 255}));
  for (const char* topic : {"/red/nv12", "/red/yuy2"}) {
    const auto image = shown(topic, 0, PJ::deserializeImage);
    EXPECT_EQ(image.encoding, "rgb8");
    ASSERT_EQ(image.data.size(), 24U) << topic;
    for (size_t i = 0; i < 24; ++i) {
      EXPECT_EQ(image.data[i], i % 3 == 0 ? 254 : 0) << topic;
    }
  }
  if (std::string(GetParam()) != "0.23.4") {  // Rerun 0.23 has no EncodedDepthImage
    EXPECT_EQ(shown("/png/gray16", 0, PJ::deserializeImage).encoding, "compressedDepth");
    EXPECT_EQ(host.object_topics.count("/png/gray8"), 0U);
    EXPECT_TRUE(host.reported("EncodedDepthImage of /png/gray8 is not shown"));
  }
}

TEST_P(RerunOverlaysTest, DepthIsACloudInFrontOfTheCamera) {
  const std::string topic = "/rig/camera/depth/cloud";
  EXPECT_NE(host.object_topics[topic].type.find("kPointCloud"), std::string::npos);
  const auto cloud = shown(topic, 0, PJ::deserializePointCloud);
  EXPECT_EQ(cloud.frame_id, "/rig/camera");
  EXPECT_EQ(cloud.timestamp_ns, 0);
  ASSERT_EQ(cloud.width, 23U);
  EXPECT_EQ(point(cloud, 14), (std::array<float, 3>{0, 0, 1}));
  EXPECT_EQ(point(cloud, 15), (std::array<float, 3>{0.01F, 0, 1}));
  // The camera changes, then the depth, then both are cleared.
  EXPECT_EQ(steps(topic), (std::vector<int64_t>{0, 1, 2, 3}));
  EXPECT_EQ(point(shown(topic, 1, PJ::deserializePointCloud), 15), (std::array<float, 3>{1, -0.01F, 0}));
  EXPECT_EQ(point(shown(topic, 2, PJ::deserializePointCloud), 15), (std::array<float, 3>{2, -0.02F, 0}));
  EXPECT_EQ(shown(topic, 3, PJ::deserializePointCloud).width, 0U);
}

TEST_P(RerunOverlaysTest, CloudHasClassColorsAndAPose) {
  const auto cloud = shown("/cloud", 0, PJ::deserializePointCloud);
  ASSERT_EQ(cloud.fields.size(), 6U);
  EXPECT_EQ(point(cloud, 1), (std::array<float, 3>{14, 5, 6}));
  EXPECT_EQ(cloud.data[12], 10);
}

TEST_P(RerunOverlaysTest, ClearRemovesWhatWasLogged) {
  const auto boxes = [&](const std::string& topic, int64_t step) {
    return shown(topic, step, PJ::deserializeSceneEntities).entities.at(0).lines.size();
  };
  // A clear of the parent that is not recursive does nothing to them; their own does.
  EXPECT_EQ(steps("/cleared/own"), (std::vector<int64_t>{0, 1}));
  EXPECT_EQ(boxes("/cleared/own", 0), 1U);
  EXPECT_EQ(boxes("/cleared/own", 1), 0U);
  EXPECT_EQ(steps("/cleared/below"), (std::vector<int64_t>{0, 2, 3}));
  EXPECT_EQ(boxes("/cleared/below", 2), 0U);
  EXPECT_EQ(boxes("/cleared/below", 3), 1U);
  EXPECT_EQ(steps("/cleared/below/points"), (std::vector<int64_t>{0, 2}));
  EXPECT_EQ(shown("/cleared/below/points", 0, PJ::deserializePointCloud).width, 1U);
  EXPECT_EQ(shown("/cleared/below/points", 2, PJ::deserializePointCloud).width, 0U);
  EXPECT_TRUE(annotations("/cleared/below/marks", 2).empty());
  // Static positions stay; the color logged later goes.
  EXPECT_EQ(shown("/cleared/kept", 0, PJ::deserializePointCloud).fields.size(), 4U);
  const auto kept = shown("/cleared/kept", 2, PJ::deserializePointCloud);
  EXPECT_EQ(kept.width, 1U);
  ASSERT_EQ(kept.fields.size(), 4U);
  EXPECT_EQ(kept.data[12], 200);
  // A static clear holds at all times.
  EXPECT_EQ(host.object_topics.count("/gone/points"), 0U);
}

TEST_P(RerunOverlaysTest, ArchetypesNotShownAreCounted) {
  EXPECT_TRUE(host.reported("GeoPoints is not shown (2 entities)"));
}

INSTANTIATE_TEST_SUITE_P(
    SdkVersions, RerunOverlaysTest, ::testing::Values("0.23.4", "0.28.2", "0.47.0"), [](const auto& test) {
      std::string name = test.param;
      std::replace(name.begin(), name.end(), '.', '_');
      return name;
    });

class RerunCasesTest : public ::testing::TestWithParam<const char*> {
 protected:
  void SetUp() override {
    ASSERT_EQ(host.import(config(dataFile(std::string("cases_") + GetParam() + ".rrd"))), "");
  }

  template <typename Deserialize>
  auto fetch(const std::string& topic, size_t entry, Deserialize&& deserialize) {
    const auto bytes = host.object_topics[topic].entries.at(entry).fetch();
    auto object = deserialize(bytes.data(), bytes.size());
    EXPECT_TRUE(object) << topic;
    return *object;
  }
  /// The parent of each frame linked by the loader itself. /_entity_tree is the name of an entity too.
  static std::map<std::string, std::string> links(RecordingHost& from) {
    const auto bytes = from.object_topics["/_entity_tree/tf"].entries.at(0).fetch();
    const auto tree = PJ::deserializeFrameTransforms(bytes.data(), bytes.size());
    EXPECT_TRUE(tree);
    std::map<std::string, std::string> parents;
    for (const auto& edge : tree->transforms) {
      EXPECT_TRUE(parents.emplace(edge.child_frame_id, edge.parent_frame_id).second) << edge.child_frame_id;
    }
    return parents;
  }
  [[nodiscard]] static bool keepsUnlogged() {
    return std::string(GetParam()) == "0.23.4";
  }

  RecordingHost host;
};

TEST_P(RerunCasesTest, RowsWithAPartOfTheComponents) {
  const auto arm = fetch("/arm/tf", 1, PJ::deserializeFrameTransforms).transforms.at(0);
  EXPECT_NEAR(arm.rotation.z, std::sqrt(0.5), 1e-6);
  EXPECT_EQ(arm.translation, (keepsUnlogged() ? PJ::sdk::Vector3{1, 2, 3} : PJ::sdk::Vector3{}));
  // Only the axes of the camera are logged again: without a matrix there is no camera.
  const auto& clouds = host.object_topics["/cam/depth/cloud"].entries;
  ASSERT_EQ(clouds.size(), 2U);
  EXPECT_EQ(fetch("/cam/depth/cloud", 1, PJ::deserializePointCloud).width, keepsUnlogged() ? 24U : 0U);
}

TEST_P(RerunCasesTest, EmptiedDepthImageHasNoCloud) {
  for (const std::string topic : {"/rig/depth/cloud", "/still/depth/cloud"}) {
    // Not again when the camera changes.
    ASSERT_EQ(host.object_topics[topic].entries.size(), 2U) << topic;
    EXPECT_EQ(fetch(topic, 0, PJ::deserializePointCloud).width, 24U) << topic;
    EXPECT_EQ(fetch(topic, 1, PJ::deserializePointCloud).width, 0U) << topic;
  }
}

TEST_P(RerunCasesTest, FirstCloudHasTheFieldsOfTheLaterOnes) {
  const auto first = fetch("/late", 0, PJ::deserializePointCloud);
  const auto second = fetch("/late", 1, PJ::deserializePointCloud);
  ASSERT_EQ(first.fields.size(), 6U);
  EXPECT_EQ(second.fields.size(), 6U);
  EXPECT_EQ(first.data[12], 200);
  EXPECT_EQ(second.data[12], 1);
}

TEST_P(RerunCasesTest, InvalidTransformDisconnects) {
  EXPECT_EQ(host.object_topics.count("/invalid/tf"), 0U);
  const auto parents = links(host);
  EXPECT_EQ(parents.at("/invalid/points"), "/invalid");
  EXPECT_EQ(parents.count("/invalid"), 0U);
}

TEST_P(RerunCasesTest, RefusedInputIsReported) {
  EXPECT_TRUE(host.reported("too long or too deep"));
  EXPECT_TRUE(host.reported("the asset of /ply is not shown"));
  EXPECT_TRUE(fetch("/ply", 0, PJ::deserializeSceneEntities).entities.at(0).models.empty());
}

TEST_P(RerunCasesTest, FramesNamedInTransforms) {
  if (std::string(GetParam()) == "0.23.4") {
    GTEST_SKIP() << "Rerun 0.23 has no named frames";
  }
  const auto parents = links(host);
  EXPECT_EQ(parents.at("/map"), "/");
  EXPECT_EQ(parents.count("/odom"), 0U);
  // The implicit frame of an entity that is not in the file.
  EXPECT_EQ(fetch("/tf/implicit/tf", 0, PJ::deserializeFrameTransforms).transforms[0].parent_frame_id, "/plain/below");
  EXPECT_EQ(parents.at("/plain/below"), "/plain");
  EXPECT_EQ(parents.at("/plain"), "/");
  // Empty names are no names.
  const auto unnamed = fetch("/tf/empty/tf", 0, PJ::deserializeFrameTransforms).transforms.at(0);
  EXPECT_EQ(unnamed.parent_frame_id, "/tf");
  EXPECT_EQ(unnamed.child_frame_id, "/tf/empty");
  EXPECT_EQ(parents.count(""), 0U);

  EXPECT_TRUE(host.reported("frame moving changes its parent: PlotJuggler keeps the first, a"));
}

TEST_P(RerunCasesTest, StoppingInTheLastEntityIsNotTheEnd) {
  if (std::string(GetParam()) == "0.23.4") {
    GTEST_SKIP() << "Rerun 0.23 has no named frames";
  }
  RecordingHost stopped;
  stopped.stop_in_entity = true;
  ASSERT_EQ(stopped.import(config(dataFile("cases_0.28.2.rrd"))), "");
  EXPECT_EQ(stopped.series["/zz|scalars"].size(), 1023U);
  const auto parents = links(stopped);
  EXPECT_EQ(parents.count("/map"), 0U);
  EXPECT_EQ(parents.at("/late"), "/");
}

INSTANTIATE_TEST_SUITE_P(SdkVersions, RerunCasesTest, ::testing::Values("0.23.4", "0.28.2"), [](const auto& test) {
  std::string name = test.param;
  std::replace(name.begin(), name.end(), '.', '_');
  return name;
});

class RerunProjectionTest : public ::testing::Test {
 protected:
  using Points = std::vector<PJ::sdk::Point2>;

  void SetUp() override {
    ASSERT_EQ(host.import(config(dataFile("projected_0.28.2.rrd"))), "");
  }

  /// The ends of the lines of the shape with this red, as seen in an image.
  Points seen(const std::string& image_topic, size_t step, uint8_t red) {
    const auto& entry = host.object_topics[image_topic + "/projected"].entries.at(step);
    EXPECT_EQ(entry.time, kStart + static_cast<int64_t>(step) * kStep);
    const auto bytes = entry.fetch();
    const auto all = PJ::deserializeImageAnnotations(bytes.data(), bytes.size());
    EXPECT_TRUE(all);
    EXPECT_EQ(all->image_topic, image_topic);
    Points out;
    for (const auto& lines : all->points) {
      EXPECT_EQ(lines.topology, PJ::sdk::AnnotationTopology::kLineList);
      for (size_t i = 0; i < lines.points.size(); ++i) {
        if (lines.colors.at(i).r == red) {
          out.push_back(lines.points[i]);
        }
      }
    }
    return out;
  }
  static void expectLine(const Points& line, const PJ::sdk::Point2& start, const PJ::sdk::Point2& end) {
    ASSERT_EQ(line.size(), 2U);
    EXPECT_NEAR(line[0].x, start.x, 1e-3);
    EXPECT_NEAR(line[0].y, start.y, 1e-3);
    EXPECT_NEAR(line[1].x, end.x, 1e-3);
    EXPECT_NEAR(line[1].y, end.y, 1e-3);
  }

  RecordingHost host;
};

TEST_F(RerunProjectionTest, ABoxFollowsTheCamera) {
  const auto& topic = host.object_topics["/world/cam/projected"];
  EXPECT_NE(topic.type.find("kImageAnnotations"), std::string::npos);
  EXPECT_NE(topic.type.find("pj_snapshot"), std::string::npos);
  EXPECT_EQ(topic.entries.size(), 3U);
  const auto has = [](const Points& points, double x, double y) {
    return std::any_of(points.begin(), points.end(), [&](const auto& p) {
      return std::abs(p.x - x) < 1e-3 && std::abs(p.y - y) < 1e-3;
    });
  };
  // The camera is turned 90 degrees around z, so (x, y, z) in the world is (y, -x, z) from it. The box corner at
  // (0.5, 1, -2) from the center, 10 in front, is seen at (1, -0.5, 8).
  const auto first = seen("/world/cam", 0, 1);
  EXPECT_EQ(first.size(), 24U);
  EXPECT_TRUE(has(first, 32 + 100 * 1 / 8.0, 24 - 110 * 0.5 / 8));
  // The camera moved by 1 along x.
  EXPECT_TRUE(has(seen("/world/cam", 1, 1), 32 + 100 * 1 / 8.0, 24 + 110 * 0.5 / 8));
  // The box is cleared.
  EXPECT_TRUE(seen("/world/cam", 2, 1).empty());
  // Below the camera, with the default color.
  EXPECT_TRUE(seen("/world/cam", 0, 200).empty());
}

// The lines go from 1 to 5 in front of the camera of steps 1 and 2, 0.1 to its right before their transforms.
TEST_F(RerunProjectionTest, WithoutATransformAShapeIsWhereItsParentIs) {
  // Before the first one.
  expectLine(seen("/world/cam", 1, 4), {42, 24}, {34, 24});
  expectLine(seen("/world/cam", 2, 4), {52, 24}, {36, 24});
  // After a Clear.
  expectLine(seen("/world/cam", 1, 9), {62, 24}, {38, 24});
  expectLine(seen("/world/cam", 2, 9), {42, 24}, {34, 24});
}

TEST_F(RerunProjectionTest, NamedFramesArePlacedByTransformsOnly) {
  EXPECT_TRUE(seen("/world/cam", 1, 6).empty());
  expectLine(seen("/world/cam", 1, 7), {42, 24}, {34, 24});
  // More than 256 frames deep.
  EXPECT_TRUE(seen("/world/cam", 1, 8).empty());
}

// From /world/a/b, (x, y, z) is at (y, 0.5 + x, 2 - z) in the world; from the camera, it is at (-y, 1 - x, 20 - z).
// The line goes from (0, 0.9, -8) to (1, 0.9, -8): (0.9, 0.5, 10) to (0.9, 1.5, 10) in the world, which the camera
// has at (0.5, -0.9, 10) and (-0.5, -0.9, 10).
TEST_F(RerunProjectionTest, TransformsAreAppliedInOrder) {
  expectLine(seen("/world/rig/eye", 0, 5), {37, 14.1}, {27, 14.1});
}

TEST_F(RerunProjectionTest, PixelsAreThoseOfTheImage) {
  expectLine(seen("/world/rig/eye/half", 0, 5), {18.5, 7.05}, {13.5, 7.05});
}

TEST(RerunSourceTest, CamerasWithoutShapesHaveNoProjection) {
  RecordingHost host;
  ASSERT_EQ(host.import(config(dataFile("scene_0.28.2.rrd"))), "");
  EXPECT_EQ(host.object_topics.count("/robot/cam/rgb"), 1U);
  for (const auto& [name, topic] : host.object_topics) {
    EXPECT_EQ(name.find("/projected"), std::string::npos) << name;
  }
}

// A sequence has no time unit: one step is shown as one second.
TEST(RerunSourceTest, SequenceTimelineReadsAsSeconds) {
  RecordingHost host;
  ASSERT_EQ(host.import(config(dataFile("scene_0.47.0.rrd"), "frame")), "");
  EXPECT_EQ(host.series["/only_frame|scalars"], (RecordingHost::Samples{{3'000'000'000, 7}}));
  EXPECT_EQ(host.series["/robot/speed|scalars"].at(9), (std::pair<int64_t, double>(9'000'000'000, 4.5)));
}

// The host offers the config of the last file for the next one, with only the path replaced.
TEST(RerunSourceTest, TimelineChosenForAnotherFileIsNotReused) {
  const std::string file = dataFile("scene_0.47.0.rrd");
  const auto chosenFor = [&](const std::string& other) {
    return nlohmann::json{{"filepath", file}, {"timeline", "frame"}, {"timeline_file", other}}.dump();
  };
  RecordingHost same;
  ASSERT_EQ(same.import(chosenFor(file)), "");
  EXPECT_EQ(same.series.count("/only_frame|scalars"), 1U);
  RecordingHost other;
  ASSERT_EQ(other.import(chosenFor("/elsewhere/plots.rrd")), "");
  EXPECT_EQ(other.series.count("/only_frame|scalars"), 0U);
  EXPECT_EQ(other.series["/robot/speed|scalars"], ramp(0.5));
}

TEST(RerunSourceTest, UnknownTimelineFallsBackToTheDefault) {
  RecordingHost host;
  ASSERT_EQ(host.import(config(dataFile("scene_0.47.0.rrd"), "from another file")), "");
  EXPECT_EQ(host.series["/robot/speed|scalars"], ramp(0.5));
}

TEST(RerunSourceTest, SeveralRecordingsAreKeptApart) {
  const auto path = std::filesystem::temp_directory_path() / "rerun_source_test_two_recordings.rrd";
  {
    std::ofstream out(path, std::ios::binary);
    for (const char* name : {"scene_0.47.0.rrd", "second_0.47.0.rrd"}) {
      out << std::ifstream(dataFile(name), std::ios::binary).rdbuf();
    }
  }
  RecordingHost host;
  const auto error = host.import(config(path.generic_string()));
  EXPECT_EQ(error, "");
  EXPECT_EQ(host.series["scene/robot/speed|scalars"], ramp(0.5));
  EXPECT_EQ(host.series["second/robot/speed|scalars"].at(0), (std::pair<int64_t, double>(kStart, 100)));
}

/// "scene" followed by "late", which starts 100 steps after it, in one file.
class LateRecordingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto path =
        std::filesystem::temp_directory_path() /
        (std::string("rerun_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".rrd");
    {
      std::ofstream out(path, std::ios::binary);
      for (const char* name : {"scene_0.47.0.rrd", "late_0.47.0.rrd"}) {
        out << std::ifstream(dataFile(name), std::ios::binary).rdbuf();
      }
    }
    ASSERT_EQ(host.import(config(path.generic_string())), "");
  }

  template <typename Deserialize>
  auto fetch(const std::string& topic, size_t entry, Deserialize&& deserialize) {
    const auto bytes = host.object_topics[topic].entries.at(entry).fetch();
    return deserialize(bytes.data(), bytes.size());
  }
  [[nodiscard]] std::vector<int64_t> steps(const std::string& topic) {
    std::vector<int64_t> out;
    for (const auto& entry : host.object_topics[topic].entries) {
      out.push_back((entry.time - kStart) / kStep);
    }
    return out;
  }

  RecordingHost host;
};

TEST_F(LateRecordingTest, StaticDataIsAtTheStartOfItsRecording) {
  EXPECT_EQ(host.series["scene/robot/mass|scalars"], (RecordingHost::Samples{{kStart, 12.5}}));
  EXPECT_EQ(host.series["late/robot/mass|scalars"], (RecordingHost::Samples{{kStart + 100 * kStep, 3}}));
  EXPECT_EQ(steps("scene/_entity_tree"), (std::vector<int64_t>{0}));
  EXPECT_EQ(steps("late/_entity_tree"), (std::vector<int64_t>{100}));
}

TEST_F(LateRecordingTest, EachRecordingHasItsOwnFrames) {
  for (const std::string recording : {"scene", "late"}) {
    const auto tf = fetch(recording + "/named/tf/tf", 0, PJ::deserializeFrameTransforms);
    ASSERT_TRUE(tf);
    EXPECT_EQ(tf->transforms[0].parent_frame_id, recording + ":map");
    EXPECT_EQ(tf->transforms[0].child_frame_id, recording + ":odom");
  }
  const auto robot = fetch("scene/robot/tf", 0, PJ::deserializeFrameTransforms);
  ASSERT_TRUE(robot);
  EXPECT_EQ(robot->transforms[0].parent_frame_id, "scene/");
  EXPECT_EQ(robot->transforms[0].child_frame_id, "scene/robot");
  const auto image = fetch("scene/robot/cam/rgb", 0, PJ::deserializeImage);
  ASSERT_TRUE(image);
  EXPECT_EQ(image->frame_id, "scene/robot/cam/rgb");
  const auto video = fetch("scene/robot/video", 0, PJ::deserializeVideoFrame);
  ASSERT_TRUE(video);
  EXPECT_EQ(video->frame_id, "scene/robot/video");

  const auto tree = fetch("scene/_entity_tree", 0, PJ::deserializeFrameTransforms);
  ASSERT_TRUE(tree);
  std::set<std::pair<std::string, std::string>> edges;
  for (const auto& link : tree->transforms) {
    edges.emplace(link.parent_frame_id, link.child_frame_id);
  }
  EXPECT_EQ(edges.count({"scene/robot/lidar", "scene/robot/lidar/points"}), 1U);
  EXPECT_EQ(edges.count({"scene/", "scene/robot"}), 0U);
}

TEST_F(LateRecordingTest, FormatAfterTheBufferCompletesTheImage) {
  EXPECT_EQ(steps("late/rgb"), (std::vector<int64_t>{100}));
  const auto image = fetch("late/rgb", 0, PJ::deserializeImage);
  ASSERT_TRUE(image);
  EXPECT_EQ(image->encoding, "rgb8");
  EXPECT_EQ(image->width, 6U);
  EXPECT_EQ(image->data.size(), 72U);

  // Its unit changes four steps later.
  EXPECT_EQ(steps("late/depth"), (std::vector<int64_t>{100, 104}));
  const auto depth = fetch("late/depth", 0, PJ::deserializeImage);
  ASSERT_TRUE(depth);
  EXPECT_EQ(depth->encoding, "16UC1");
  const auto rescaled = fetch("late/depth", 1, PJ::deserializeImage);
  ASSERT_TRUE(rescaled);
  EXPECT_EQ(rescaled->encoding, "32FC1");
  float meters = 0;
  std::memcpy(&meters, rescaled->data.data(), sizeof(meters));
  EXPECT_EQ(meters, 4.0F);
  EXPECT_FALSE(host.reported("images of late"));
}

TEST_F(LateRecordingTest, ChangingTheFrameMovesTheCloud) {
  // The frame logged again at step 102 is the same.
  EXPECT_EQ(steps("late/points"), (std::vector<int64_t>{100, 101, 103}));
  const char* const frames[] = {"late/points", "late:odom", "late:map"};
  for (size_t i = 0; i < 3; ++i) {
    const auto cloud = fetch("late/points", i, PJ::deserializePointCloud);
    ASSERT_TRUE(cloud);
    EXPECT_EQ(cloud->frame_id, frames[i]);
    EXPECT_EQ(cloud->width, 1U);
  }
}

TEST(RerunSourceTest, ComponentsOverTheLimitAreReported) {
  RecordingHost host;
  auto limited = nlohmann::json::parse(config(dataFile("scene_0.47.0.rrd")));
  limited["max_array_size"] = 1;
  ASSERT_EQ(host.import(limited.dump()), "");
  EXPECT_EQ(host.series.count("/robot/wheels|left"), 0U);
  EXPECT_EQ(host.series.count("/robot/speed|scalars"), 1U);
  EXPECT_TRUE(host.reported("Scalars:scalars of /robot/wheels has 2 values"));
}

TEST(RerunSourceTest, HostWithoutObjectStoreStillGetsScalars) {
  RecordingHost host(false);
  ASSERT_EQ(host.import(config(dataFile("scene_0.23.4.rrd"))), "");
  EXPECT_EQ(host.series["/robot/speed|scalars"], ramp(0.5));
  EXPECT_TRUE(host.reported("no object store"));
}

// "Stop and Keep" in PlotJuggler: what was read stays, and it is not an error.
TEST(RerunSourceTest, StoppingKeepsWhatWasRead) {
  RecordingHost host;
  host.stop_after_updates = 1;
  EXPECT_EQ(host.import(config(dataFile("scene_0.47.0.rrd"))), "");
  EXPECT_EQ(host.series["/custom|count"], ramp(1));
  EXPECT_EQ(host.series.size(), 2U);  // with the label
  EXPECT_TRUE(host.object_topics.empty());
}

TEST(RerunSourceTest, StoppingLinksTheEntitiesReadSoFar) {
  RecordingHost host;
  host.stop_after_updates = 3;  // after /custom, /events and /named/points
  ASSERT_EQ(host.import(config(dataFile("scene_0.47.0.rrd"))), "");
  ASSERT_EQ(host.object_topics.count("/named/points"), 1U);
  ASSERT_EQ(host.object_topics["/_entity_tree"].entries.size(), 1U);
  const auto bytes = host.object_topics["/_entity_tree"].entries[0].fetch();
  const auto tree = PJ::deserializeFrameTransforms(bytes.data(), bytes.size());
  ASSERT_TRUE(tree);
  ASSERT_EQ(tree->transforms.size(), 2U);
  EXPECT_EQ(tree->transforms[0].child_frame_id, "/named/points");
  EXPECT_EQ(tree->transforms[1].child_frame_id, "/named");
}

TEST(RerunSourceTest, ErrorsNameTheCause) {
  RecordingHost host;
  EXPECT_NE(host.import(config(dataFile("generate.py"))).find("not a Rerun"), std::string::npos);
  EXPECT_NE(host.import(config("/nonexistent.rrd")).find("cannot open"), std::string::npos);
  EXPECT_NE(host.import("{}").find("no filepath"), std::string::npos);
}

}  // namespace
