// SPDX-License-Identifier: MIT
#include "class_colors.hpp"

#include <array>
#include <cmath>
#include <memory>

namespace pj_rerun {
namespace {

std::shared_ptr<arrow::Array> fieldOf(const arrow::Array* array, const char* name, arrow::Type::type type) {
  std::shared_ptr<arrow::Array> found;
  if (array != nullptr && array->type_id() == arrow::Type::STRUCT) {
    found = static_cast<const arrow::StructArray&>(*array).GetFieldByName(name);
  }
  return found != nullptr && found->type_id() == type ? found : nullptr;
}

/// An array of struct<id, label, color>.
struct InfoArray {
  explicit InfoArray(const arrow::Array* infos)
      : ids(fieldOf(infos, "id", arrow::Type::UINT16)),
        labels(fieldOf(infos, "label", arrow::Type::STRING)),
        colors(fieldOf(infos, "color", arrow::Type::UINT32)) {}

  template <typename Info>
  void read(int64_t at, Info& out) const {
    if (labels != nullptr && !labels->IsNull(at)) {
      out.label = static_cast<const arrow::StringArray&>(*labels).GetString(at);
    }
    if (colors != nullptr && !colors->IsNull(at)) {
      out.color = toColor(static_cast<const arrow::UInt32Array&>(*colors).Value(at));
    }
  }

  std::shared_ptr<arrow::Array> ids;
  std::shared_ptr<arrow::Array> labels;
  std::shared_ptr<arrow::Array> colors;
};

}  // namespace

ClassTable readAnnotationContext(const ComponentColumn* column, int64_t row) {
  const Instances context = instancesOf({column, row});
  if (context.array == nullptr || context.array->type_id() != arrow::Type::LIST ||
      context.array->IsNull(context.first)) {
    return {};
  }
  const auto& lists = static_cast<const arrow::ListArray&>(*context.array);
  // list<struct<class_id, class_description: struct<info, keypoint_annotations: list<info>, ...>>>
  const auto ids = fieldOf(lists.values().get(), "class_id", arrow::Type::UINT16);
  const auto description = fieldOf(lists.values().get(), "class_description", arrow::Type::STRUCT);
  const InfoArray infos(fieldOf(description.get(), "info", arrow::Type::STRUCT).get());
  const auto keypoints = fieldOf(description.get(), "keypoint_annotations", arrow::Type::LIST);
  const auto* keypoint_lists = static_cast<const arrow::ListArray*>(keypoints.get());
  const InfoArray keypoint_infos(keypoint_lists == nullptr ? nullptr : keypoint_lists->values().get());
  if (ids == nullptr) {
    return {};
  }
  ClassTable classes;
  const int64_t first = lists.value_offset(context.first);
  for (int64_t i = first; i < first + lists.value_length(context.first); ++i) {
    ClassInfo& entry = classes[static_cast<const arrow::UInt16Array&>(*ids).Value(i)];
    infos.read(i, entry);
    if (keypoint_infos.ids == nullptr || keypoint_lists->IsNull(i)) {
      continue;
    }
    const int64_t first_keypoint = keypoint_lists->value_offset(i);
    for (int64_t k = first_keypoint; k < first_keypoint + keypoint_lists->value_length(i); ++k) {
      keypoint_infos.read(k, entry.keypoints[static_cast<const arrow::UInt16Array&>(*keypoint_infos.ids).Value(k)]);
    }
  }
  return classes;
}

PJ::sdk::ColorRGBA automaticColor(uint16_t id) {
  // Steps of the golden ratio around the color wheel keep neighboring ids apart.
  constexpr double kGoldenRatio = 0.61803398874989485;
  constexpr double kSaturation = 0.75;
  constexpr double kValue = 0.9;
  const double hue = std::fmod(id * kGoldenRatio, 1.0) * 6;
  const auto channel = [&](double offset) {
    const double k = std::fmod(offset + hue, 6.0);
    const double level = kValue * (1 - kSaturation * std::clamp(std::min(k, 4 - k), 0.0, 1.0));
    return static_cast<uint8_t>(std::lround(255 * level));
  };
  return {channel(5), channel(3), channel(1), 255};
}

PJ::sdk::ColorRGBA colorOfClass(const ClassTable& classes, uint16_t id) {
  const auto it = classes.find(id);
  return it != classes.end() && it->second.color ? *it->second.color : automaticColor(id);
}

InstanceStyle::InstanceStyle(const Archetype& from, const ClassTable& classes)
    : colors_(from.values<arrow::UInt32Type>("colors")),
      class_ids_(from.values<arrow::UInt16Type>("class_ids")),
      keypoint_ids_(from.values<arrow::UInt16Type>("keypoint_ids")),
      labels_(from.instances("labels")),
      classes_(classes) {
  const Instances show = from.instances("show_labels");
  if (show.array != nullptr && show.array->type_id() == arrow::Type::BOOL) {
    show_labels_ = static_cast<const arrow::BooleanArray&>(*show.array).Value(show.first);
  }
}

const ClassInfo* InstanceStyle::classOf(int64_t instance) const {
  const uint16_t* id = class_ids_.at(instance);
  if (id == nullptr && keypoint_ids_.count == 0) {
    return nullptr;
  }
  const auto it = classes_.find(id == nullptr ? uint16_t{0} : *id);
  return it == classes_.end() ? nullptr : &it->second;
}

const KeypointInfo* InstanceStyle::keypointOf(int64_t instance) const {
  const uint16_t* id = keypoint_ids_.at(instance);
  const ClassInfo* parent = id == nullptr ? nullptr : classOf(instance);
  if (parent == nullptr) {
    return nullptr;
  }
  const auto it = parent->keypoints.find(*id);
  return it == parent->keypoints.end() ? nullptr : &it->second;
}

PJ::sdk::ColorRGBA InstanceStyle::color(int64_t instance) const {
  if (const uint32_t* own = colors_.at(instance)) {
    return toColor(*own);
  }
  if (const uint16_t* keypoint = keypoint_ids_.at(instance)) {
    const KeypointInfo* info = keypointOf(instance);
    return info != nullptr && info->color ? *info->color : automaticColor(*keypoint);
  }
  const uint16_t* id = class_ids_.at(instance);
  return id == nullptr ? kDefaultColor : colorOfClass(classes_, *id);
}

std::string InstanceStyle::label(int64_t instance) const {
  std::string own = labels_.text(instance);
  if (!own.empty()) {
    return own;
  }
  if (keypoint_ids_.count > 0) {
    const KeypointInfo* info = keypointOf(instance);
    return info == nullptr ? std::string{} : info->label;
  }
  const ClassInfo* info = classOf(instance);
  return info == nullptr ? std::string{} : info->label;
}

bool InstanceStyle::showsLabels(int64_t instances) const {
  // Rerun documents "a certain threshold" without the number.
  constexpr int64_t kMaxAutomatic = 30;
  return show_labels_.value_or(labels_.count == 1 || instances <= kMaxAutomatic);
}

}  // namespace pj_rerun
