// SPDX-License-Identifier: MIT
#include "annotation_convert.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pj_rerun {
namespace {

using PJ::sdk::AnnotationTopology;
using PJ::sdk::Point2;
using PJ::sdk::PointsAnnotation;

/// Image pixels.
constexpr double kDefaultLineWidth = 2.0;
constexpr double kDefaultPointSize = 4.0;

constexpr ComponentSpec kComponents[] = {
    {"Boxes2D:half_sizes", ValueType::kVec2, ComponentRole::kPrimary},
    {"Boxes2D:centers", ValueType::kVec2},
    {"Boxes2D:colors", ValueType::kU32},
    {"Boxes2D:radii", ValueType::kFloat},
    {"Boxes2D:labels", ValueType::kText},
    {"Boxes2D:show_labels", ValueType::kBool},
    {"Boxes2D:class_ids", ValueType::kU16},
    {"Points2D:positions", ValueType::kVec2, ComponentRole::kPrimary},
    {"Points2D:colors", ValueType::kU32},
    {"Points2D:radii", ValueType::kFloat},
    {"Points2D:labels", ValueType::kText},
    {"Points2D:show_labels", ValueType::kBool},
    {"Points2D:class_ids", ValueType::kU16},
    {"Points2D:keypoint_ids", ValueType::kU16},
    {"LineStrips2D:strips", ValueType::kStrip2, ComponentRole::kPrimary},
    {"LineStrips2D:colors", ValueType::kU32},
    {"LineStrips2D:radii", ValueType::kFloat},
    {"LineStrips2D:labels", ValueType::kText},
    {"LineStrips2D:show_labels", ValueType::kBool},
    {"LineStrips2D:class_ids", ValueType::kU16},
    {"Arrows2D:vectors", ValueType::kVec2, ComponentRole::kPrimary},
    {"Arrows2D:origins", ValueType::kVec2},
    {"Arrows2D:colors", ValueType::kU32},
    {"Arrows2D:radii", ValueType::kFloat},
    {"Arrows2D:labels", ValueType::kText},
    {"Arrows2D:show_labels", ValueType::kBool},
    {"Arrows2D:class_ids", ValueType::kU16},
};

using Vec2s = Values<arrow::FloatType, 2>;

/// nullopt when the instance has no finite value.
std::optional<Point2> pointAt(const Vec2s& values, int64_t instance) {
  const float* v = values.at(instance);
  if (v == nullptr || !std::isfinite(v[0]) || !std::isfinite(v[1])) {
    return std::nullopt;
  }
  return Point2{v[0], v[1]};
}

/// nullptr when the instance has no finite one.
const float* radiusAt(const Values<arrow::FloatType, 1>& radii, int64_t instance) {
  const float* radius = radii.at(instance);
  return radius != nullptr && std::isfinite(*radius) ? radius : nullptr;
}

/// A negative radius is in screen points: PlotJuggler's annotations only have image pixels.
double widthOf(const float* radius) {
  return radius == nullptr ? kDefaultLineWidth : 2 * std::abs(static_cast<double>(*radius));
}

class AnnotationBuilder {
 public:
  AnnotationBuilder(const ComponentRows& rows, const ClassTable& classes, PJ::sdk::ImageAnnotations& out)
      : rows_(rows), classes_(classes), out_(out) {}

  void addAll() {
    addBoxes();
    addPoints();
    addLineStrips();
    addArrows();
  }

 private:
  void addLabel(const InstanceStyle& style, int64_t instance, int64_t instances, const Point2& at) {
    if (!style.showsLabels(instances)) {
      return;
    }
    PJ::sdk::TextAnnotation text;
    text.text = style.label(instance);
    if (!text.text.empty()) {
      text.position = at;
      text.color = style.color(instance);
      out_.texts.push_back(std::move(text));
    }
  }

  void addLines(
      AnnotationTopology topology, std::vector<Point2> points, const float* radius, PJ::sdk::ColorRGBA color) {
    PointsAnnotation lines;
    lines.topology = topology;
    lines.points = std::move(points);
    lines.thickness = widthOf(radius);
    lines.color = color;
    out_.points.push_back(std::move(lines));
  }

  void addBoxes() {
    const Archetype boxes(rows_, "Boxes2D");
    const auto half_sizes = boxes.values<arrow::FloatType, 2>("half_sizes");
    const auto centers = boxes.values<arrow::FloatType, 2>("centers");
    const auto radii = boxes.values<arrow::FloatType>("radii");
    const InstanceStyle style(boxes, classes_);
    for (int64_t i = 0; i < half_sizes.count; ++i) {
      const auto half = pointAt(half_sizes, i);
      const auto center = centers.count == 0 ? Point2{} : pointAt(centers, i);
      if (!half || !center) {
        continue;
      }
      const double left = center->x - std::abs(half->x);
      const double right = center->x + std::abs(half->x);
      const double top = center->y - std::abs(half->y);
      const double bottom = center->y + std::abs(half->y);
      addLines(
          AnnotationTopology::kLineLoop, {{left, top}, {right, top}, {right, bottom}, {left, bottom}},
          radiusAt(radii, i), style.color(i));
      addLabel(style, i, half_sizes.count, {left, top});
    }
  }

  void addPoints() {
    const Archetype points(rows_, "Points2D");
    const auto positions = points.values<arrow::FloatType, 2>("positions");
    const auto radii = points.values<arrow::FloatType>("radii");
    const InstanceStyle style(points, classes_);
    PointsAnnotation dots;
    dots.topology = AnnotationTopology::kPoints;
    dots.thickness = kDefaultPointSize;
    for (int64_t i = 0; i < positions.count; ++i) {
      const auto position = pointAt(positions, i);
      if (!position) {
        continue;
      }
      if (const float* radius = radiusAt(radii, i)) {
        PJ::sdk::CircleAnnotation disc;
        disc.center = *position;
        disc.radius = std::abs(static_cast<double>(*radius));
        // PlotJuggler draws an outline at least one screen pixel wide: small discs stay visible.
        disc.thickness = 0;
        disc.color = style.color(i);
        disc.fill_color = disc.color;
        out_.circles.push_back(disc);
      } else {
        dots.points.push_back(*position);
        dots.colors.push_back(style.color(i));
      }
      addLabel(style, i, positions.count, *position);
    }
    if (!dots.points.empty()) {
      dots.color = dots.colors.front();
      out_.points.push_back(std::move(dots));
    }
  }

  void addLineStrips() {
    const Archetype lines(rows_, "LineStrips2D");
    const auto radii = lines.values<arrow::FloatType>("radii");
    const InstanceStyle style(lines, classes_);
    const Instances strips = lines.instances("strips");
    strips.forEachStrip<2>([&](int64_t i, const Vec2s& strip) {
      std::vector<Point2> points;
      points.reserve(static_cast<size_t>(strip.count));
      for (int64_t k = 0; k < strip.count; ++k) {
        if (const auto point = pointAt(strip, k)) {
          points.push_back(*point);
        }
      }
      if (!points.empty()) {
        const Point2 start = points.front();
        addLines(AnnotationTopology::kLineStrip, std::move(points), radiusAt(radii, i), style.color(i));
        addLabel(style, i, strips.count, start);
      }
    });
  }

  void addArrows() {
    const Archetype arrows(rows_, "Arrows2D");
    const auto vectors = arrows.values<arrow::FloatType, 2>("vectors");
    const auto origins = arrows.values<arrow::FloatType, 2>("origins");
    const auto radii = arrows.values<arrow::FloatType>("radii");
    const InstanceStyle style(arrows, classes_);
    for (int64_t i = 0; i < vectors.count; ++i) {
      const auto vector = pointAt(vectors, i);
      const auto origin = origins.count == 0 ? Point2{} : pointAt(origins, i);
      const double length = vector ? std::hypot(vector->x, vector->y) : 0;
      if (!origin || length < 1e-9) {
        continue;
      }
      const Point2 tip{origin->x + vector->x, origin->y + vector->y};
      // The two sides of the head go back from the tip, 30 degrees off the shaft.
      const double head = std::min(length / 3, 4 * std::max(widthOf(radiusAt(radii, i)), kDefaultLineWidth)) / length;
      const double along = head * std::sqrt(0.75);
      const double across = head * 0.5;
      const Point2 left{tip.x - along * vector->x + across * vector->y, tip.y - along * vector->y - across * vector->x};
      const Point2 right{
          tip.x - along * vector->x - across * vector->y, tip.y - along * vector->y + across * vector->x};
      addLines(
          AnnotationTopology::kLineList, {*origin, tip, tip, left, tip, right}, radiusAt(radii, i), style.color(i));
      addLabel(style, i, vectors.count, *origin);
    }
  }

  const ComponentRows& rows_;
  const ClassTable& classes_;
  PJ::sdk::ImageAnnotations& out_;
};

/// The part of a segment that is within the image. The ends can be so far away that a float cannot tell where the
/// segment crosses it.
std::optional<std::pair<Point2, Point2>> clipToImage(
    const Point2& a, const Point2& b, const std::array<double, 2>& size) {
  const double dx = b.x - a.x;
  const double dy = b.y - a.y;
  if (!std::isfinite(dx) || !std::isfinite(dy)) {
    return std::nullopt;
  }
  double first = 0;  // from 0 at `a` to 1 at `b`
  double last = 1;
  const auto clip = [&](double from, double delta, double high) {
    if (delta == 0) {
      return from >= 0 && from <= high;
    }
    const auto [enter, leave] = std::minmax({-from / delta, (high - from) / delta});
    first = std::max(first, enter);
    last = std::min(last, leave);
    return first <= last;
  };
  if (!clip(a.x, dx, size[0]) || !clip(a.y, dy, size[1])) {
    return std::nullopt;
  }
  const auto at = [&](double t) {
    return Point2{std::clamp(a.x + t * dx, 0.0, size[0]), std::clamp(a.y + t * dy, 0.0, size[1])};
  };
  return std::pair{first == 0 ? a : at(first), last == 1 ? b : at(last)};
}

}  // namespace

const ComponentTable& annotationComponents() {
  static constexpr ComponentTable kTable{kComponents};
  return kTable;
}

PJ::sdk::ImageAnnotations makeImageAnnotations(
    const ComponentRows& rows, const ClassTable& classes, std::string image_topic, PJ::Timestamp time) {
  PJ::sdk::ImageAnnotations out;
  out.image_topic = std::move(image_topic);
  AnnotationBuilder(rows, classes, out).addAll();
  // Without a shape, a topic and a time the message would have no bytes, which is no message at all.
  out.timestamp_ns = time == 0 && out.empty() ? 1 : time;
  return out;
}

std::optional<std::pair<Point2, Point2>> projectSegment(
    PJ::sdk::Vector3 a, PJ::sdk::Vector3 b, const Pinhole& pinhole) {
  constexpr double kNear = 0.05;
  const auto isFinite = [](const PJ::sdk::Vector3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
  };
  if (!pinhole.resolution || !isFinite(a) || !isFinite(b) || (a.z < kNear && b.z < kNear)) {
    return std::nullopt;
  }
  const auto cut = [&](PJ::sdk::Vector3& behind, const PJ::sdk::Vector3& front) {
    const double t = (kNear - behind.z) / (front.z - behind.z);
    behind = {behind.x + t * (front.x - behind.x), behind.y + t * (front.y - behind.y), kNear};
  };
  if (a.z < kNear) {
    cut(a, b);
  } else if (b.z < kNear) {
    cut(b, a);
  }
  const auto pixel = [&](const PJ::sdk::Vector3& v) {
    return Point2{
        pinhole.focal_length[0] * v.x / v.z + pinhole.principal_point[0],
        pinhole.focal_length[1] * v.y / v.z + pinhole.principal_point[1]};
  };
  return clipToImage(pixel(a), pixel(b), *pinhole.resolution);
}

void addProjection(
    const PJ::sdk::SceneEntity& shapes, const Affine& camera_from_shapes, const Pinhole& pinhole, size_t& bytes_left,
    PJ::sdk::ImageAnnotations& out) {
  const Affine rdf_from_shapes = multiply(Affine{rdfFromCamera(pinhole), {}}, camera_from_shapes);
  PointsAnnotation lines;
  lines.topology = AnnotationTopology::kLineList;
  lines.thickness = kDefaultLineWidth;
  const auto add = [&](const PJ::sdk::Vector3& a, const PJ::sdk::Vector3& b, const PJ::sdk::ColorRGBA& color) {
    constexpr size_t kBytes = 2 * (sizeof(Point2) + sizeof(PJ::sdk::ColorRGBA));
    const auto segment = projectSegment(apply(rdf_from_shapes, a), apply(rdf_from_shapes, b), pinhole);
    if (segment && bytes_left >= kBytes) {
      bytes_left -= kBytes;
      lines.points.insert(lines.points.end(), {segment->first, segment->second});
      lines.colors.insert(lines.colors.end(), 2, color);
    }
  };
  for (const auto& line : shapes.lines) {
    // Boxes are pairs of indices, strips plain points.
    const bool indexed = !line.indices.empty();
    const size_t count = indexed ? line.indices.size() : line.points.size();
    for (size_t i = 1; i < count; i += indexed ? 2 : 1) {
      const size_t from = indexed ? line.indices[i - 1] : i - 1;
      const size_t to = indexed ? line.indices[i] : i;
      const auto& a = line.points[from];
      const auto& b = line.points[to];
      add({a.x, a.y, a.z}, {b.x, b.y, b.z}, line.colors.empty() ? line.color : line.colors[from]);
    }
  }
  for (const auto& arrow : shapes.arrows) {
    const Affine at{toMatrix(arrow.pose.orientation), arrow.pose.position};
    add(at.translation, apply(at, {arrow.shaft_length + arrow.head_length, 0, 0}), arrow.color);
  }
  if (!lines.points.empty()) {
    lines.color = lines.colors.front();
    out.points.push_back(std::move(lines));
  }
}

}  // namespace pj_rerun
