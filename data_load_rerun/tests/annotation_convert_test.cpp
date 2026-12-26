// SPDX-License-Identifier: MIT
#include "annotation_convert.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <pj_base/builtin/image_annotations_codec.hpp>

#include "logged.hpp"

namespace pj_rerun {
namespace {

using PJ::sdk::AnnotationTopology;
using PJ::sdk::ColorRGBA;
using PJ::sdk::Point2;

class Logged2D : public Logged<Logged2D> {
 public:
  [[nodiscard]] PJ::sdk::ImageAnnotations annotations(const ClassTable& classes = {}, PJ::Timestamp time = 5) const {
    return makeImageAnnotations(rows(), classes, "/image", time);
  }
};

const ClassTable kClasses = {
    {1, {ColorRGBA{10, 20, 30, 255}, "person", {{3, {ColorRGBA{7, 7, 7, 255}, "nose"}}, {4, {std::nullopt, "eye"}}}}},
    {2, {std::nullopt, "car"}}};

TEST(AnnotationConvertTest, BoxesAreLoopsWithLabels) {
  const auto out = Logged2D()
                       .add("Boxes2D:half_sizes", 2, {1, 2, 5, 5})
                       .add("Boxes2D:centers", 2, {10, 20, 50, 50})
                       .add("Boxes2D:radii", 1, {1.5F})
                       .add<arrow::UInt16Builder>("Boxes2D:class_ids", 1, {1, 2})
                       .annotations(kClasses);
  EXPECT_EQ(out.image_topic, "/image");
  EXPECT_EQ(out.timestamp_ns, 5);
  ASSERT_EQ(out.points.size(), 2U);
  EXPECT_EQ(out.points[0].topology, AnnotationTopology::kLineLoop);
  EXPECT_EQ(out.points[0].points, (std::vector<Point2>{{9, 18}, {11, 18}, {11, 22}, {9, 22}}));
  EXPECT_EQ(out.points[0].thickness, 3);
  EXPECT_EQ(out.points[0].color, (ColorRGBA{10, 20, 30, 255}));
  EXPECT_EQ(out.points[1].color, automaticColor(2));
  ASSERT_EQ(out.texts.size(), 2U);
  EXPECT_EQ(out.texts[0].text, "person");
  EXPECT_EQ(out.texts[0].position, (Point2{9, 18}));
  EXPECT_EQ(out.texts[1].text, "car");
}

TEST(AnnotationConvertTest, LabelsCanBeHidden) {
  Logged2D logged;
  logged.add("Boxes2D:half_sizes", 2, {1, 1}).add<arrow::StringBuilder, std::string>("Boxes2D:labels", 1, {"mine"});
  ASSERT_EQ(logged.annotations().texts.size(), 1U);
  EXPECT_EQ(logged.annotations().texts[0].text, "mine");
  logged.add<arrow::BooleanBuilder>("Boxes2D:show_labels", 1, {false});
  EXPECT_TRUE(logged.annotations().texts.empty());
}

TEST(AnnotationConvertTest, PointsAreDotsOrDiscs) {
  Logged2D logged;
  logged.add("Points2D:positions", 2, {1, 2, 3, 4, std::numeric_limits<float>::quiet_NaN(), 0})
      .add<arrow::UInt32Builder>("Points2D:colors", 1, {0x01020304, 0x05060708});
  const auto dots = logged.annotations();
  ASSERT_EQ(dots.points.size(), 1U);
  EXPECT_EQ(dots.points[0].topology, AnnotationTopology::kPoints);
  EXPECT_EQ(dots.points[0].points, (std::vector<Point2>{{1, 2}, {3, 4}}));
  EXPECT_EQ(dots.points[0].colors, (std::vector<ColorRGBA>{{1, 2, 3, 4}, {5, 6, 7, 8}}));

  logged.add("Points2D:radii", 1, {2, -3});
  const auto discs = logged.annotations();
  EXPECT_TRUE(discs.points.empty());
  ASSERT_EQ(discs.circles.size(), 2U);
  EXPECT_EQ(discs.circles[0].radius, 2);
  EXPECT_EQ(discs.circles[1].radius, 3);
  EXPECT_EQ(discs.circles[1].center, (Point2{3, 4}));
  EXPECT_EQ(discs.circles[1].fill_color, (ColorRGBA{5, 6, 7, 8}));
}

TEST(AnnotationConvertTest, KeypointsHaveTheirOwnStyle) {
  const auto out = Logged2D()
                       .add("Points2D:positions", 2, {1, 2, 3, 4, 5, 6})
                       .add<arrow::UInt16Builder>("Points2D:class_ids", 1, {1})
                       .add<arrow::UInt16Builder>("Points2D:keypoint_ids", 1, {3, 4, 99})
                       .annotations(kClasses);
  ASSERT_EQ(out.points.size(), 1U);
  EXPECT_EQ(out.points[0].colors, (std::vector<ColorRGBA>{{7, 7, 7, 255}, automaticColor(4), automaticColor(99)}));
  ASSERT_EQ(out.texts.size(), 2U);
  EXPECT_EQ(out.texts[0].text, "nose");
  EXPECT_EQ(out.texts[1].text, "eye");
}

TEST(AnnotationConvertTest, StripsAndArrows) {
  const auto out = Logged2D()
                       .addStrips("LineStrips2D:strips", {{0, 0, 1, 0, 1, 1}, {}, {5, 5, 6, 6}}, 2)
                       .add("Arrows2D:vectors", 2, {30, 0, 0, 0})
                       .add("Arrows2D:origins", 2, {1, 1})
                       .annotations();
  ASSERT_EQ(out.points.size(), 3U);
  EXPECT_EQ(out.points[0].topology, AnnotationTopology::kLineStrip);
  EXPECT_EQ(out.points[0].points, (std::vector<Point2>{{0, 0}, {1, 0}, {1, 1}}));
  EXPECT_EQ(out.points[1].points.size(), 2U);
  // The arrow without a length is not drawn.
  const auto& arrow = out.points[2];
  EXPECT_EQ(arrow.topology, AnnotationTopology::kLineList);
  ASSERT_EQ(arrow.points.size(), 6U);
  EXPECT_EQ(arrow.points[0], (Point2{1, 1}));
  EXPECT_EQ(arrow.points[1], (Point2{31, 1}));
  EXPECT_LT(arrow.points[3].x, 31);
  EXPECT_NEAR(arrow.points[3].y - 1, 1 - arrow.points[5].y, 1e-9);
}

const Pinhole kCamera{.focal_length = {100, 110}, .principal_point = {32, 24}, .resolution = {{64, 48}}};

TEST(ProjectionTest, SegmentsAreCutAtTheNearPlane) {
  const auto front = projectSegment({1, -0.5, 8}, {0, 0, 10}, kCamera);
  ASSERT_TRUE(front);
  EXPECT_NEAR(front->first.x, 44.5, 1e-9);
  EXPECT_NEAR(front->first.y, 17.125, 1e-9);
  EXPECT_EQ(front->second, (Point2{32, 24}));

  EXPECT_FALSE(projectSegment({0, 0, -1}, {0, 0, 0.04}, kCamera));
  // A third of the way it is at the near plane, at (1/300, 0, 0.05).
  for (const bool swapped : {false, true}) {
    const PJ::sdk::Vector3 behind{-0.01, -0.02, -0.05};
    const PJ::sdk::Vector3 before{0.03, 0.04, 0.25};
    const auto crossing = swapped ? projectSegment(before, behind, kCamera) : projectSegment(behind, before, kCamera);
    ASSERT_TRUE(crossing);
    const Point2& cut = swapped ? crossing->second : crossing->first;
    const Point2& kept = swapped ? crossing->first : crossing->second;
    EXPECT_NEAR(cut.x, 32 + 100.0 / 15, 1e-9);
    EXPECT_NEAR(cut.y, 24, 1e-9);
    EXPECT_NEAR(kept.x, 44, 1e-9);
    EXPECT_NEAR(kept.y, 41.6, 1e-9);
  }
}

TEST(ProjectionTest, OnlyWhatIsInTheImageRemains) {
  EXPECT_FALSE(projectSegment({10, 0, 1}, {11, 0, 1}, kCamera));
  // Past a corner: the ends are beyond different sides, yet it does not enter.
  EXPECT_FALSE(projectSegment({0.2, -0.4, 1}, {0.6, 0.1, 1}, kCamera));
  // Across the image, with both ends outside.
  const auto across = projectSegment({-1e6F, 0, 1}, {1e6F, 0, 1}, kCamera);
  ASSERT_TRUE(across);
  EXPECT_NEAR(across->first.x, 0, 1e-6);
  EXPECT_NEAR(across->second.x, 64, 1e-6);
  EXPECT_EQ(across->first.y, 24);
  EXPECT_FALSE(projectSegment({NAN, 0, 1}, {0, 0, 1}, kCamera));
  EXPECT_FALSE(projectSegment({0, 0, 1}, {0, 0, INFINITY}, kCamera));
  Pinhole unsized = kCamera;
  unsized.resolution.reset();
  EXPECT_FALSE(projectSegment({0, 0, 1}, {0, 0, 2}, unsized));
}

TEST(ProjectionTest, ShapesFollowTheAxesOfTheCamera) {
  PJ::sdk::SceneEntity shapes;
  auto& arrow = shapes.arrows.emplace_back();
  arrow.pose = {{10, -1, 2}, {0, 0, std::sqrt(0.5), std::sqrt(0.5)}};  // along y, 2 up
  arrow.shaft_length = 1.5;
  arrow.head_length = 0.5;
  arrow.color = {1, 2, 3, 255};
  Pinhole camera = kCamera;
  camera.axes = {ViewDir::kForward, ViewDir::kLeft, ViewDir::kUp};
  PJ::sdk::ImageAnnotations out;
  size_t bytes = 40;
  addProjection(shapes, {}, camera, bytes, out);
  ASSERT_EQ(out.points.size(), 1U);
  ASSERT_EQ(out.points[0].points.size(), 2U);
  EXPECT_NEAR(out.points[0].points[0].x, 42, 1e-9);
  EXPECT_NEAR(out.points[0].points[0].y, 2, 1e-9);
  EXPECT_NEAR(out.points[0].points[1].x, 22, 1e-9);
  EXPECT_NEAR(out.points[0].points[1].y, 2, 1e-9);
  EXPECT_EQ(out.points[0].colors, (std::vector<ColorRGBA>(2, {1, 2, 3, 255})));
  // The bytes are spent.
  EXPECT_EQ(bytes, 0U);
  addProjection(shapes, {}, camera, bytes, out);
  EXPECT_EQ(out.points.size(), 1U);
}

// PlotJuggler takes an object without bytes for one that could not be read.
TEST(AnnotationConvertTest, NothingToDrawIsStillAnObject) {
  EXPECT_FALSE(PJ::serializeImageAnnotations(makeImageAnnotations({}, {}, "", 0)).empty());
}

TEST(AnnotationConvertTest, RadiusThatIsNoNumberIsAbsent) {
  Logged2D logged;
  logged.add("Points2D:positions", 2, {1, 2}).add("Points2D:radii", 1, {NAN});
  EXPECT_TRUE(logged.annotations().circles.empty());
  EXPECT_EQ(logged.annotations().points.size(), 1U);
}

}  // namespace
}  // namespace pj_rerun
