// SPDX-License-Identifier: MIT
#include "scene_convert.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace pj_rerun {
namespace {

using PJ::sdk::ColorRGBA;
using PJ::sdk::Point3;
using PJ::sdk::SceneEntity;

const float kHalf = std::sqrt(0.5F);

/// The components of an entity, each in a row of its own.
class Logged {
 public:
  /// Instances of `size` numbers each; plain numbers when it is 1.
  template <typename Builder = arrow::FloatBuilder>
  Logged& add(const std::string& name, int32_t size, const std::vector<typename Builder::value_type>& numbers) {
    auto items = std::make_shared<Builder>();
    std::shared_ptr<arrow::ArrayBuilder> instances = items;
    if (size > 1) {
      instances = std::make_shared<arrow::FixedSizeListBuilder>(arrow::default_memory_pool(), items, size);
    }
    arrow::ListBuilder rows(arrow::default_memory_pool(), instances);
    EXPECT_TRUE(rows.Append().ok());
    for (size_t i = 0; i < numbers.size(); ++i) {
      if (size > 1 && i % static_cast<size_t>(size) == 0) {
        EXPECT_TRUE(static_cast<arrow::FixedSizeListBuilder&>(*instances).Append().ok());
      }
      EXPECT_TRUE(items->Append(numbers[i]).ok());
    }
    return add(name, rows);
  }

  Logged& addStrips(const std::string& name, const std::vector<std::vector<float>>& strips) {
    auto items = std::make_shared<arrow::FloatBuilder>();
    auto points = std::make_shared<arrow::FixedSizeListBuilder>(arrow::default_memory_pool(), items, 3);
    auto instances = std::make_shared<arrow::ListBuilder>(arrow::default_memory_pool(), points);
    arrow::ListBuilder rows(arrow::default_memory_pool(), instances);
    EXPECT_TRUE(rows.Append().ok());
    for (const auto& strip : strips) {
      EXPECT_TRUE(instances->Append().ok());
      for (size_t i = 0; i < strip.size(); ++i) {
        EXPECT_TRUE(i % 3 != 0 || points->Append().ok());
        EXPECT_TRUE(items->Append(strip[i]).ok());
      }
    }
    return add(name, rows);
  }

  Logged& addBlob(const std::string& name, const std::string& bytes) {
    auto items = std::make_shared<arrow::UInt8Builder>();
    auto instances = std::make_shared<arrow::ListBuilder>(arrow::default_memory_pool(), items);
    arrow::ListBuilder rows(arrow::default_memory_pool(), instances);
    EXPECT_TRUE(rows.Append().ok());
    EXPECT_TRUE(instances->Append().ok());
    for (const char byte : bytes) {
      EXPECT_TRUE(items->Append(static_cast<uint8_t>(byte)).ok());
    }
    return add(name, rows);
  }

  [[nodiscard]] SceneEntity scene(const ClassTable& classes = {}) const {
    auto out = makeSceneEntities(rows_, classes, "/id", "frame");
    EXPECT_EQ(out.entities.size(), 1U);
    return out.entities.at(0);
  }

 private:
  Logged& add(const std::string& name, arrow::ListBuilder& rows) {
    columns_.push_back({name, "", std::static_pointer_cast<arrow::ListArray>(rows.Finish().ValueOrDie())});
    rows_[name] = {&columns_.back(), 0};
    return *this;
  }

  std::deque<ComponentColumn> columns_;
  ComponentRows rows_;
};

template <typename T>
void expectAt(const T& actual, double x, double y, double z) {
  EXPECT_NEAR(actual.x, x, 1e-5);
  EXPECT_NEAR(actual.y, y, 1e-5);
  EXPECT_NEAR(actual.z, z, 1e-5);
}

/// Where the rotation takes +x.
PJ::sdk::Vector3 xAxis(const PJ::sdk::Quaternion& q) {
  return {1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y + q.w * q.z), 2 * (q.x * q.z - q.w * q.y)};
}

TEST(SceneConvertTest, EntityFollowsItsFrame) {
  const auto entity = Logged().scene();
  EXPECT_EQ(entity.id, "/id");
  EXPECT_EQ(entity.frame_id, "frame");
  EXPECT_TRUE(entity.frame_locked);
  EXPECT_EQ(entity.timestamp_ns, 0);
}

TEST(SceneConvertTest, BoxesAreWireframesByDefault) {
  const auto entity = Logged()
                          .add("Boxes3D:half_sizes", 3, {1, 2, 3, 1, 1, 1})
                          .add("Boxes3D:centers", 3, {10, 0, 0})
                          .add("Boxes3D:quaternions", 4, {0, 0, kHalf, kHalf})
                          .scene();
  EXPECT_TRUE(entity.cubes.empty());
  ASSERT_EQ(entity.lines.size(), 1U);
  const auto& edges = entity.lines[0];
  EXPECT_EQ(edges.type, PJ::sdk::LineType::kLineList);
  ASSERT_EQ(edges.points.size(), 16U);
  EXPECT_EQ(edges.colors.size(), 16U);
  ASSERT_EQ(edges.indices.size(), 2U * 12U * 2U);
  // The first corner (-1, -2, -3), turned by 90 degrees around z.
  expectAt(edges.points[0], 12, -1, -3);
  // Twelve distinct edges: four of each length.
  std::map<int, int> edges_by_length;
  std::set<std::pair<uint32_t, uint32_t>> distinct;
  for (size_t i = 0; i < 24; i += 2) {
    const auto& a = edges.points[edges.indices[i]];
    const auto& b = edges.points[edges.indices[i + 1]];
    ++edges_by_length[static_cast<int>(std::lround(std::hypot(a.x - b.x, a.y - b.y, a.z - b.z)))];
    distinct.emplace(edges.indices[i], edges.indices[i + 1]);
  }
  EXPECT_EQ(edges_by_length, (std::map<int, int>{{2, 4}, {4, 4}, {6, 4}}));
  EXPECT_EQ(distinct.size(), 12U);
  EXPECT_GE(edges.indices[24], 8U);  // the second box has its own corners
}

TEST(SceneConvertTest, SolidBoxesAreCubes) {
  const auto entity = Logged()
                          .add("Boxes3D:half_sizes", 3, {1, 2, 3, 4, 5, 6})
                          .add("Boxes3D:centers", 3, {1, 1, 1})
                          .add<arrow::UInt32Builder>("Boxes3D:colors", 1, {0x01020304, 0x05060708, 0x09090909})
                          .add<arrow::UInt8Builder>("Boxes3D:fill_mode", 1, {3})
                          .scene();
  EXPECT_TRUE(entity.lines.empty());
  ASSERT_EQ(entity.cubes.size(), 2U);
  expectAt(entity.cubes[1].size, 8, 10, 12);
  expectAt(entity.cubes[1].pose.position, 1, 1, 1);  // the only center repeats
  EXPECT_EQ(entity.cubes[1].color, (ColorRGBA{5, 6, 7, 8}));
}

TEST(SceneConvertTest, RoundShapes) {
  const auto entity = Logged()
                          .add("Ellipsoids3D:half_sizes", 3, {1, 2, 3})
                          .add("Cylinders3D:lengths", 1, {4})
                          .add("Cylinders3D:radii", 1, {0.5})
                          .add("Cylinders3D:centers", 3, {1, 2, 3})
                          .add("Capsules3D:lengths", 1, {2})
                          .add("Capsules3D:radii", 1, {0.25})
                          .add("Capsules3D:quaternions", 4, {0, kHalf, 0, kHalf})  // z becomes x
                          .scene();
  ASSERT_EQ(entity.spheres.size(), 3U);
  expectAt(entity.spheres[0].size, 2, 4, 6);
  ASSERT_EQ(entity.cylinders.size(), 2U);
  expectAt(entity.cylinders[0].size, 1, 1, 4);
  expectAt(entity.cylinders[0].pose.position, 1, 2, 3);
  // The capsule starts at the origin.
  expectAt(entity.cylinders[1].size, 0.5, 0.5, 2);
  expectAt(entity.cylinders[1].pose.position, 1, 0, 0);
  expectAt(entity.spheres[1].pose.position, 0, 0, 0);
  expectAt(entity.spheres[2].pose.position, 2, 0, 0);
  expectAt(entity.spheres[2].size, 0.5, 0.5, 0.5);
}

TEST(SceneConvertTest, ArrowsPointAlongTheirVector) {
  const auto entity = Logged()
                          .add("Arrows3D:vectors", 3, {2, 0, 0, -2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, -1})
                          .add("Arrows3D:origins", 3, {0, 0, 0, 1, 1, 1})
                          .add("Arrows3D:radii", 1, {0.05F, -2})
                          .scene();
  ASSERT_EQ(entity.arrows.size(), 4U);  // one has no direction
  expectAt(xAxis(entity.arrows[0].pose.orientation), 1, 0, 0);
  expectAt(xAxis(entity.arrows[1].pose.orientation), -1, 0, 0);
  expectAt(xAxis(entity.arrows[2].pose.orientation), 0, 0, 1);
  expectAt(xAxis(entity.arrows[3].pose.orientation), 0, 0, -1);
  expectAt(entity.arrows[2].pose.position, 1, 1, 1);
  EXPECT_NEAR(entity.arrows[2].shaft_length + entity.arrows[2].head_length, 3, 1e-6);
  EXPECT_NEAR(entity.arrows[0].shaft_diameter, 0.1, 1e-6);
  EXPECT_GT(entity.arrows[2].shaft_diameter, 0);  // a radius in pixels
}

TEST(SceneConvertTest, LineStrips) {
  const auto entity = Logged()
                          .addStrips("LineStrips3D:strips", {{0, 0, 0, 1, 0, 0, 1, 1, 0}, {}, {5, 5, 5, 6, 6, 6}})
                          .add("LineStrips3D:radii", 1, {0.1F, -2})
                          .scene();
  ASSERT_EQ(entity.lines.size(), 3U);
  EXPECT_EQ(entity.lines[0].type, PJ::sdk::LineType::kLineStrip);
  EXPECT_EQ(entity.lines[0].points, (std::vector<Point3>{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}}));
  EXPECT_EQ(entity.lines[2].points, (std::vector<Point3>{{5, 5, 5}, {6, 6, 6}}));
  EXPECT_NEAR(entity.lines[0].thickness, 0.2, 1e-6);
  EXPECT_FALSE(entity.lines[0].scale_invariant);
  EXPECT_TRUE(entity.lines[2].scale_invariant);
}

TEST(SceneConvertTest, MeshDropsTrianglesWithoutTheirVertices) {
  Logged logged;
  logged.add("Mesh3D:vertex_positions", 3, {0, 0, 0, 1, 0, 0, 0, 1, 0})
      .add<arrow::UInt32Builder>("Mesh3D:triangle_indices", 3, {0, 1, 2, 0, 1, 3, 0xFFFFFFFF, 0, 1})
      .add<arrow::UInt32Builder>("Mesh3D:albedo_factor", 1, {0x01020304});
  const auto entity = logged.scene();
  ASSERT_EQ(entity.triangles.size(), 1U);
  EXPECT_EQ(entity.triangles[0].indices, (std::vector<uint32_t>{0, 1, 2}));
  EXPECT_EQ(entity.triangles[0].color, (ColorRGBA{1, 2, 3, 4}));
  EXPECT_TRUE(entity.triangles[0].colors.empty());

  logged.add<arrow::UInt32Builder>("Mesh3D:triangle_indices", 3, {7, 8, 9})
      .add<arrow::UInt32Builder>("Mesh3D:vertex_colors", 1, {0xFF0000FF, 0x00FF00FF});
  EXPECT_TRUE(logged.scene().triangles.empty());
  logged.add<arrow::UInt32Builder>("Mesh3D:triangle_indices", 3, {});
  const auto plain = logged.scene();
  ASSERT_EQ(plain.triangles.size(), 1U);
  ASSERT_EQ(plain.triangles[0].colors.size(), 3U);
  EXPECT_EQ(plain.triangles[0].colors[2], (ColorRGBA{0, 255, 0, 255}));
}

TEST(SceneConvertTest, AssetTypeIsReadFromTheBytes) {
  const auto typeOf = [](const std::string& bytes) {
    const auto entity = Logged().addBlob("Asset3D:blob", bytes).scene();
    return entity.models.size() == 1 ? entity.models[0].media_type : "none";
  };
  EXPECT_EQ(typeOf("glTF\x02"), "model/gltf-binary");
  EXPECT_EQ(typeOf("solid cube"), "model/stl");
  EXPECT_EQ(typeOf(std::string(80, 's') + std::string("\x01\0\0\0", 4) + std::string(50, 'x')), "model/stl");
  EXPECT_EQ(typeOf("# cube\nv 0 0 0\n"), "model/obj");
  EXPECT_EQ(typeOf("???"), "");
  EXPECT_EQ(typeOf(""), "none");
}

TEST(SceneConvertTest, EachInstancePoseDrawsTheMeshOrAsset) {
  const auto entity = Logged()
                          .add("Mesh3D:vertex_positions", 3, {1, 0, 0, 0, 1, 0, 0, 0, 1})
                          .addBlob("Asset3D:blob", "glTF")
                          .add("InstancePoses3D:translations", 3, {0, 0, 1, 0, 0, 2})
                          .add("InstancePoses3D:scales", 3, {1, 1, 1, 2, 3, 4})
                          .add("InstancePoses3D:quaternions", 4, {0, 0, kHalf, kHalf})
                          .scene();
  ASSERT_EQ(entity.triangles.size(), 2U);
  // Scaled, then turned by 90 degrees around z, then moved.
  expectAt(entity.triangles[1].points[0], 0, 2, 2);
  expectAt(entity.triangles[1].points[1], -3, 0, 2);
  ASSERT_EQ(entity.models.size(), 2U);
  expectAt(entity.models[1].scale, 2, 3, 4);
  expectAt(entity.models[1].pose.position, 0, 0, 2);
  EXPECT_NEAR(entity.models[1].pose.orientation.z, kHalf, 1e-6);
  EXPECT_EQ(entity.models[1].data.size(), 4U);
}

TEST(SceneConvertTest, SolidsPairWithInstancePoses) {
  Logged logged;
  logged.add("Ellipsoids3D:half_sizes", 3, {1, 1, 1, 2, 2, 2})
      .add("Ellipsoids3D:centers", 3, {1, 0, 0})
      .add("InstancePoses3D:translations", 3, {0, 0, 1, 0, 0, 2, 0, 0, 3})
      .add("InstancePoses3D:mat3x3", 9, {2, 0, 0, 0, 3, 0, 0, 0, 4});
  const auto entity = logged.scene();
  ASSERT_EQ(entity.spheres.size(), 3U);
  expectAt(entity.spheres[0].pose.position, 2, 0, 1);
  expectAt(entity.spheres[0].size, 4, 6, 8);
  expectAt(entity.spheres[2].pose.position, 2, 0, 3);
  expectAt(entity.spheres[2].size, 8, 12, 16);  // the last ellipsoid repeats
  // An invalid rotation hides the shape.
  logged.add("InstancePoses3D:quaternions", 4, {0, 0, 0, 0});
  EXPECT_TRUE(logged.scene().spheres.empty());
}

TEST(SceneConvertTest, ClassColorsApplyWithoutAnOwnColor) {
  const ClassTable classes = {{7, {ColorRGBA{10, 20, 30, 255}, "car"}}, {8, {std::nullopt, "unknown"}}};
  Logged logged;
  logged.add("Ellipsoids3D:half_sizes", 3, {1, 1, 1, 1, 1, 1, 1, 1, 1})
      .add<arrow::UInt16Builder>("Ellipsoids3D:class_ids", 1, {7, 8, 9});
  const auto entity = logged.scene(classes);
  ASSERT_EQ(entity.spheres.size(), 3U);
  EXPECT_EQ(entity.spheres[0].color, (ColorRGBA{10, 20, 30, 255}));
  EXPECT_NE(entity.spheres[1].color, entity.spheres[0].color);
  EXPECT_EQ(entity.spheres[1].color, entity.spheres[2].color);
  logged.add<arrow::UInt32Builder>("Ellipsoids3D:colors", 1, {0x01020304});
  EXPECT_EQ(logged.scene(classes).spheres[0].color, (ColorRGBA{1, 2, 3, 4}));
}

TEST(SceneConvertTest, OtherTypesAreIgnored) {
  Logged logged;
  logged.add("Boxes3D:half_sizes", 2, {1, 2})
      .add("Ellipsoids3D:half_sizes", 1, {1, 2, 3})
      .add("LineStrips3D:strips", 3, {1, 2, 3})
      .add("Asset3D:blob", 3, {1, 2, 3})
      .add("Mesh3D:vertex_positions", 3, {0, 0, 0, 1, 0, 0, 0, 1, 0})
      .add("Mesh3D:vertex_colors", 1, {1, 2, 3})
      .add("InstancePoses3D:rotation_axis_angles", 4, {0, 0, 1, 1});
  const auto entity = logged.scene();
  EXPECT_TRUE(entity.lines.empty());
  EXPECT_TRUE(entity.spheres.empty());
  EXPECT_TRUE(entity.models.empty());
  ASSERT_EQ(entity.triangles.size(), 1U);
  EXPECT_TRUE(entity.triangles[0].colors.empty());
}

}  // namespace
}  // namespace pj_rerun
