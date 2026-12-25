// SPDX-License-Identifier: MIT
#pragma once

#include <arrow/api.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <pj_base/builtin/frame_transforms.hpp>
#include <pj_base/builtin/scene_entities.hpp>
#include <pj_base/span.hpp>
#include <string>
#include <string_view>

#include "chunk.hpp"
#include "transform_math.hpp"

/// Typed access to the components that make up an object.
namespace pj_rerun {

enum class ValueType {
  kFloat,
  kVec2,
  kVec3,
  kVec4,
  kMat3,
  kIndices,
  kStrip2,
  kStrip3,
  kAxisAngle,
  kBool,
  kU8,
  kU16,
  kU32,
  kBlob,
  kText
};
[[nodiscard]] bool matches(ValueType expected, const arrow::DataType& type);

/// What a component is to the object it belongs to.
enum class ComponentRole {
  kNone,
  kPrimary,  ///< Its instances are the shapes or points: nothing is drawn without it.
  kSecondary,
  kPose,  ///< Of InstancePoses3D.
};

struct ComponentSpec {
  std::string_view name;
  ValueType type;
  ComponentRole role = ComponentRole::kSecondary;
};

/// The components that one kind of object is made of.
class ComponentTable {
 public:
  explicit constexpr ComponentTable(PJ::Span<const ComponentSpec> components) : components_(components) {}

  [[nodiscard]] ComponentRole role(std::string_view component) const;
  /// Whether `column` has the Arrow type expected of its component.
  [[nodiscard]] bool isReadable(const ComponentColumn& column) const;
  /// Whether a component, listed or not, is of an archetype of this table.
  [[nodiscard]] bool hasArchetypeOf(std::string_view component) const;

 private:
  [[nodiscard]] const ComponentSpec* find(std::string_view component) const;
  PJ::Span<const ComponentSpec> components_;
};

[[nodiscard]] bool isArrayOf(const arrow::DataType& type, int32_t size, arrow::Type::type item);

/// `count` values of N numbers each, inside an Arrow array.
template <typename ArrowType, size_t N>
struct Values {
  using Number = typename ArrowType::c_type;
  const Number* data = nullptr;
  int64_t count = 0;

  /// The value of an instance. Past the end the last one repeats, as in Rerun; nullptr when there is none.
  [[nodiscard]] const Number* at(int64_t instance) const {
    return count == 0 ? nullptr : data + std::min(instance, count - 1) * static_cast<int64_t>(N);
  }
  [[nodiscard]] std::optional<std::array<double, N>> numbers(int64_t instance) const {
    const Number* value = at(instance);
    if (value == nullptr) {
      return std::nullopt;
    }
    std::array<double, N> out{};
    std::copy_n(value, N, out.begin());
    return out;
  }
  [[nodiscard]] std::optional<PJ::sdk::Vector3> vector(int64_t instance) const {
    const Number* v = at(instance);
    return v == nullptr ? std::nullopt : std::optional(PJ::sdk::Vector3{v[0], v[1], v[2]});
  }
};

/// `count` values from position `first` of an array; none when its type is another.
template <typename ArrowType, size_t N>
[[nodiscard]] Values<ArrowType, N> valuesOf(const arrow::Array* array, int64_t first, int64_t count) {
  if (array == nullptr || count <= 0) {
    return {};
  }
  if constexpr (N > 1) {
    if (!isArrayOf(*array->type(), static_cast<int32_t>(N), ArrowType::type_id)) {
      return {};
    }
    const auto& lists = static_cast<const arrow::FixedSizeListArray&>(*array);
    first = (first + lists.offset()) * static_cast<int64_t>(N);
    array = lists.values().get();
  }
  if (array->type_id() != ArrowType::type_id) {
    return {};
  }
  return {static_cast<const arrow::NumericArray<ArrowType>&>(*array).raw_values() + first, count};
}

/// The instances of one component in one row of the file.
struct Instances {
  const arrow::Array* array = nullptr;
  int64_t first = 0;
  int64_t count = 0;

  /// The text of an instance; empty when it has none.
  [[nodiscard]] std::string text(int64_t instance) const;
  /// Calls visit(strip index, points of N numbers) for each strip of a component made of them.
  template <size_t N, typename Visit>
  void forEachStrip(Visit&& visit) const {
    if (array == nullptr || !matches(N == 2 ? ValueType::kStrip2 : ValueType::kStrip3, *array->type())) {
      return;
    }
    const auto& lists = static_cast<const arrow::ListArray&>(*array);
    for (int64_t i = 0; i < count; ++i) {
      const int64_t at = first + i;
      visit(i, valuesOf<arrow::FloatType, N>(lists.values().get(), lists.value_offset(at), lists.value_length(at)));
    }
  }
};
[[nodiscard]] Instances instancesOf(const ComponentRow& at);

/// The components of one archetype.
class Archetype {
 public:
  Archetype(const ComponentRows& rows, std::string_view name) : rows_(rows), prefix_(std::string(name) + ":") {}

  [[nodiscard]] ComponentRow row(std::string_view field) const;
  [[nodiscard]] Instances instances(std::string_view field) const {
    return instancesOf(row(field));
  }
  template <typename ArrowType, size_t N = 1>
  [[nodiscard]] Values<ArrowType, N> values(std::string_view field) const {
    const Instances found = instances(field);
    return valuesOf<ArrowType, N>(found.array, found.first, found.count);
  }

 private:
  const ComponentRows& rows_;
  std::string prefix_;
};

/// The transforms given by the components of an archetype, one per instance.
class Transforms {
 public:
  Transforms(const Archetype& from, std::string_view translations);

  [[nodiscard]] int64_t count() const;
  /// nullopt when its rotation is invalid.
  [[nodiscard]] std::optional<Affine> at(int64_t instance) const;

 private:
  Values<arrow::FloatType, 3> translations_;
  Values<arrow::FloatType, 4> quaternions_;
  Values<arrow::FloatType, 3> axes_;
  Values<arrow::FloatType, 1> angles_;
  Values<arrow::FloatType, 3> scales_;
  Values<arrow::FloatType, 9> matrices_;
};

/// Rerun stores 0xRRGGBBAA.
[[nodiscard]] PJ::sdk::ColorRGBA toColor(uint32_t rgba);

}  // namespace pj_rerun
