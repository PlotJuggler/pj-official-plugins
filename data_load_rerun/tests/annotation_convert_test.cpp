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
