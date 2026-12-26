// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <pj_base/builtin/image_annotations.hpp>
#include <string>

#include "component_values.hpp"

/// Rerun's AnnotationContext: the colors and labels of classes and of the keypoints within them.
namespace pj_rerun {

struct KeypointInfo {
  std::optional<PJ::sdk::ColorRGBA> color;
  std::string label;
};
struct ClassInfo {
  std::optional<PJ::sdk::ColorRGBA> color;
  std::string label;
  std::map<uint16_t, KeypointInfo> keypoints = {};
};
using ClassTable = std::map<uint16_t, ClassInfo>;

/// The classes of an "AnnotationContext:context" component; empty when it has none.
[[nodiscard]] ClassTable readAnnotationContext(const ComponentColumn* column, int64_t row);

/// The color of an instance without a color or a class.
inline constexpr PJ::sdk::ColorRGBA kDefaultColor{200, 200, 200, 255};
/// The color of a class or keypoint that no context gives a color to. Always the same for an id; it is not the one
/// Rerun picks.
[[nodiscard]] PJ::sdk::ColorRGBA automaticColor(uint16_t id);
[[nodiscard]] PJ::sdk::ColorRGBA colorOfClass(const ClassTable& classes, uint16_t id);

/// The colors and labels of the instances of an archetype: their own, else those of their keypoint or class.
class InstanceStyle {
 public:
  InstanceStyle(const Archetype& from, const ClassTable& classes);

  /// Whether the instances have a color of their own, or a class or keypoint to take one from.
  [[nodiscard]] bool hasColors() const {
    return colors_.count > 0 || class_ids_.count > 0 || keypoint_ids_.count > 0;
  }
  [[nodiscard]] PJ::sdk::ColorRGBA color(int64_t instance) const;
  [[nodiscard]] std::string label(int64_t instance) const;
  /// Whether Rerun shows the labels of `instances` instances.
  [[nodiscard]] bool showsLabels(int64_t instances) const;

 private:
  /// The class of an instance in the context; nullptr when it has none. Keypoints without a class are of class 0.
  [[nodiscard]] const ClassInfo* classOf(int64_t instance) const;
  [[nodiscard]] const KeypointInfo* keypointOf(int64_t instance) const;

  Values<arrow::UInt32Type, 1> colors_;
  Values<arrow::UInt16Type, 1> class_ids_;
  Values<arrow::UInt16Type, 1> keypoint_ids_;
  Instances labels_;
  std::optional<bool> show_labels_;
  const ClassTable& classes_;
};

}  // namespace pj_rerun
