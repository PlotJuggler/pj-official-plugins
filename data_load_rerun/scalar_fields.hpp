// SPDX-License-Identifier: MIT
#pragma once

#include <arrow/api.h>

#include <cstdint>
#include <memory>
#include <pj_base/sdk/plugin_data_api.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace pj_rerun {

/// One plottable value inside a component instance.
struct LeafSpec {
  std::string suffix;  ///< Appended to the field name: "", "/x", "[3]", "/axis/x", ...
  PJ::PrimitiveType type = PJ::PrimitiveType::kFloat64;

  bool operator==(const LeafSpec&) const = default;
};

/// The number of leaves of an instance type, without listing them: nested lists multiply. Stops at 2^32.
[[nodiscard]] uint64_t countLeaves(const arrow::DataType& type);
/// The leaves of an instance type. Variable-length content (blobs, tensors) has none, nor has a type with too many.
[[nodiscard]] std::vector<LeafSpec> leafSpecs(const arrow::DataType& type, std::string_view component_type);

/// Reads the leaves of the instances of one component column.
class LeafReader {
 public:
  /// `instances` is the values array of the component's list column. Its leaves are those of leafSpecs().
  explicit LeafReader(const std::shared_ptr<arrow::Array>& instances);

  /// Value of leaf `leaf` of the instance at `index` of the values array; null when it or a parent is null.
  [[nodiscard]] PJ::sdk::ValueRef value(size_t leaf, int64_t index) const;
  [[nodiscard]] size_t leafCount() const {
    return leaves_.size();
  }

 private:
  /// The instance `i` of the component lies at `i * multiplier + offset` of `array`.
  struct Position {
    std::shared_ptr<arrow::Array> array;
    int64_t multiplier = 1;
    int64_t offset = 0;
  };
  struct Leaf {
    Position position;
    std::vector<Position> parents;  ///< Those that contain nulls.
  };
  void collect(const Position& position, std::vector<Position> parents);

  std::vector<Leaf> leaves_;
};

/// "Scalars:scalars" -> "scalars" (Scalars is Rerun's plain number, its name adds nothing), "Transform3D:scale" ->
/// "Transform3D/scale", a user-defined "foo" -> "foo".
[[nodiscard]] std::string fieldBaseName(std::string_view component_name);

}  // namespace pj_rerun
