// SPDX-License-Identifier: MIT
#include "scalar_fields.hpp"

#include <algorithm>
#include <array>
#include <pj_arrow_helpers/arrow_helpers.hpp>

namespace pj_rerun {
namespace {

using pj::arrow_helpers::arrowTypeToPrimitive;
using pj::arrow_helpers::getArrowValueRef;
using pj::arrow_helpers::isSupportedArrowType;

constexpr int32_t kMaxFixedSize = 64;
/// Of one instance; above what the dialog lets through.
constexpr uint64_t kMaxLeaves = 10'000;

/// Component types that are geometric vectors; others of the same size (ranges, lat/lon) must not read as x/y.
bool isVector(std::string_view component_type) {
  static constexpr std::array<std::string_view, 9> kVectors = {"Translation3D", "Scale3D",    "RotationQuat",
                                                               "Position2D",    "Position3D", "HalfSize2D",
                                                               "HalfSize3D",    "Vector2D",   "Vector3D"};
  const size_t dot = component_type.rfind('.');
  const std::string_view name = dot == std::string_view::npos ? component_type : component_type.substr(dot + 1);
  return std::find(kVectors.begin(), kVectors.end(), name) != kVectors.end();
}

void appendLeaves(const arrow::DataType& type, const std::string& prefix, bool vector, std::vector<LeafSpec>& out) {
  if (isSupportedArrowType(type.id())) {
    out.push_back({prefix, arrowTypeToPrimitive(type.id())});
  } else if (type.id() == arrow::Type::STRUCT) {
    for (const auto& field : type.fields()) {
      appendLeaves(*field->type(), prefix + "/" + field->name(), field->name() == "axis", out);
    }
  } else if (type.id() == arrow::Type::FIXED_SIZE_LIST) {
    const auto& list = static_cast<const arrow::FixedSizeListType&>(type);
    if (countLeaves(type) == 0) {
      return;  // nested lists of nothing would still be walked item by item
    }
    for (int32_t i = 0; i < list.list_size(); ++i) {
      const bool named = vector && list.list_size() <= 4;
      const std::string suffix =
          named ? std::string("/") + "xyzw"[static_cast<size_t>(i)] : "[" + std::to_string(i) + "]";
      appendLeaves(*list.value_type(), prefix + suffix, false, out);
    }
  }
}

}  // namespace

uint64_t countLeaves(const arrow::DataType& type) {
  constexpr uint64_t kMaxCount = uint64_t{1} << 32U;
  if (isSupportedArrowType(type.id())) {
    return 1;
  }
  uint64_t count = 0;
  if (type.id() == arrow::Type::STRUCT) {
    for (const auto& field : type.fields()) {
      count = std::min(count + countLeaves(*field->type()), kMaxCount);
    }
  } else if (type.id() == arrow::Type::FIXED_SIZE_LIST) {
    const auto& list = static_cast<const arrow::FixedSizeListType&>(type);
    if (list.list_size() <= kMaxFixedSize) {
      count = std::min(countLeaves(*list.value_type()) * static_cast<uint64_t>(list.list_size()), kMaxCount);
    }
  }
  return count;
}

std::vector<LeafSpec> leafSpecs(const arrow::DataType& type, std::string_view component_type) {
  std::vector<LeafSpec> out;
  if (countLeaves(type) <= kMaxLeaves) {
    appendLeaves(type, "", isVector(component_type), out);
  }
  return out;
}

LeafReader::LeafReader(const std::shared_ptr<arrow::Array>& instances) {
  if (countLeaves(*instances->type()) <= kMaxLeaves) {
    collect({instances, 1, 0}, {});
  }
}

// Visits the type tree in the order of appendLeaves(), so leaf N here is leaf N there.
void LeafReader::collect(const Position& position, std::vector<Position> parents) {
  const auto& array = position.array;
  const auto type = array->type_id();
  if (isSupportedArrowType(type)) {
    leaves_.push_back({position, std::move(parents)});
    return;
  }
  if (array->null_count() > 0) {
    parents.push_back(position);
  }
  if (type == arrow::Type::STRUCT) {
    const auto& record = static_cast<const arrow::StructArray&>(*array);
    for (int i = 0; i < record.num_fields(); ++i) {
      collect({record.field(i), position.multiplier, position.offset}, parents);
    }
  } else if (type == arrow::Type::FIXED_SIZE_LIST) {
    const auto& list = static_cast<const arrow::FixedSizeListArray&>(*array);
    const int64_t size = list.list_type()->list_size();
    if (countLeaves(*array->type()) == 0) {
      return;
    }
    // The multiplier divides the number of leaves, so it stays below kMaxLeaves.
    for (int64_t i = 0; i < size; ++i) {
      collect({list.values(), position.multiplier * size, (position.offset + list.offset()) * size + i}, parents);
    }
  }
}

PJ::sdk::ValueRef LeafReader::value(size_t leaf, int64_t index) const {
  const Leaf& source = leaves_[leaf];
  for (const Position& parent : source.parents) {
    if (parent.array->IsNull(index * parent.multiplier + parent.offset)) {
      return PJ::NullValue{};
    }
  }
  const Position& position = source.position;
  return getArrowValueRef(position.array, index * position.multiplier + position.offset, position.array->type_id());
}

std::string fieldBaseName(std::string_view component_name) {
  constexpr std::string_view kScalars = "Scalars:";
  if (component_name.substr(0, kScalars.size()) == kScalars) {
    return std::string(component_name.substr(kScalars.size()));
  }
  std::string name(component_name);
  std::replace(name.begin(), name.end(), ':', '/');
  return name;
}

}  // namespace pj_rerun
