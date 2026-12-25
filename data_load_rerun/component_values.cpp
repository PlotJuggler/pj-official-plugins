// SPDX-License-Identifier: MIT
#include "component_values.hpp"

namespace pj_rerun {

bool isArrayOf(const arrow::DataType& type, int32_t size, arrow::Type::type item) {
  if (type.id() != arrow::Type::FIXED_SIZE_LIST) {
    return false;
  }
  const auto& list = static_cast<const arrow::FixedSizeListType&>(type);
  return list.list_size() == size && list.value_type()->id() == item;
}

bool matches(ValueType expected, const arrow::DataType& type) {
  const auto isStripOf = [&](int32_t size) {
    return type.id() == arrow::Type::LIST &&
           isArrayOf(*static_cast<const arrow::ListType&>(type).value_type(), size, arrow::Type::FLOAT);
  };
  switch (expected) {
    case ValueType::kFloat:
      return type.id() == arrow::Type::FLOAT;
    case ValueType::kVec2:
      return isArrayOf(type, 2, arrow::Type::FLOAT);
    case ValueType::kVec3:
      return isArrayOf(type, 3, arrow::Type::FLOAT);
    case ValueType::kVec4:
      return isArrayOf(type, 4, arrow::Type::FLOAT);
    case ValueType::kMat3:
      return isArrayOf(type, 9, arrow::Type::FLOAT);
    case ValueType::kIndices:
      return isArrayOf(type, 3, arrow::Type::UINT32);
    case ValueType::kStrip2:
      return isStripOf(2);
    case ValueType::kStrip3:
      return isStripOf(3);
    case ValueType::kAxisAngle: {
      if (type.id() != arrow::Type::STRUCT) {
        return false;
      }
      const auto& record = static_cast<const arrow::StructType&>(type);
      const auto axis = record.GetFieldByName("axis");
      const auto angle = record.GetFieldByName("angle");
      return axis && angle && isArrayOf(*axis->type(), 3, arrow::Type::FLOAT) &&
             angle->type()->id() == arrow::Type::FLOAT;
    }
    case ValueType::kBool:
      return type.id() == arrow::Type::BOOL;
    case ValueType::kU8:
      return type.id() == arrow::Type::UINT8;
    case ValueType::kU16:
      return type.id() == arrow::Type::UINT16;
    case ValueType::kU32:
      return type.id() == arrow::Type::UINT32;
    case ValueType::kBlob:
      return type.id() == arrow::Type::LIST || type.id() == arrow::Type::LARGE_LIST ||
             type.id() == arrow::Type::BINARY || type.id() == arrow::Type::LARGE_BINARY;
    case ValueType::kText:
      return type.id() == arrow::Type::STRING;
  }
  return false;
}

const ComponentSpec* ComponentTable::find(std::string_view component) const {
  const auto it =
      std::find_if(components_.begin(), components_.end(), [&](const auto& c) { return c.name == component; });
  return it == components_.end() ? nullptr : &*it;
}

ComponentRole ComponentTable::role(std::string_view component) const {
  const ComponentSpec* known = find(component);
  return known == nullptr ? ComponentRole::kNone : known->role;
}

bool ComponentTable::isReadable(const ComponentColumn& column) const {
  const ComponentSpec* known = find(column.name);
  return known != nullptr && matches(known->type, *column.data->value_type());
}

bool ComponentTable::hasArchetypeOf(std::string_view component) const {
  const std::string_view prefix = component.substr(0, component.find(':') + 1);
  return !prefix.empty() && std::any_of(components_.begin(), components_.end(), [&](const auto& c) {
    return c.name.substr(0, prefix.size()) == prefix;
  });
}

std::string Instances::text(int64_t instance) const {
  if (instance >= count || array->type_id() != arrow::Type::STRING || array->IsNull(first + instance)) {
    return {};
  }
  return static_cast<const arrow::StringArray&>(*array).GetString(first + instance);
}

Instances instancesOf(const ComponentRow& at) {
  const int64_t count = at.column == nullptr ? 0 : at.column->count(at.row);
  return count == 0 ? Instances{}
                    : Instances{at.column->data->values().get(), at.column->data->value_offset(at.row), count};
}

ComponentRow Archetype::row(std::string_view field) const {
  const auto it = rows_.find(prefix_ + std::string(field));
  return it == rows_.end() ? ComponentRow{} : it->second;
}

Transforms::Transforms(const Archetype& from, std::string_view translations)
    : translations_(from.values<arrow::FloatType, 3>(translations)),
      quaternions_(from.values<arrow::FloatType, 4>("quaternions")),
      scales_(from.values<arrow::FloatType, 3>("scales")),
      matrices_(from.values<arrow::FloatType, 9>("mat3x3")) {
  const Instances rotations = from.instances("rotation_axis_angles");
  if (rotations.array != nullptr && matches(ValueType::kAxisAngle, *rotations.array->type())) {
    const auto& record = static_cast<const arrow::StructArray&>(*rotations.array);
    axes_ = valuesOf<arrow::FloatType, 3>(record.GetFieldByName("axis").get(), rotations.first, rotations.count);
    angles_ = valuesOf<arrow::FloatType, 1>(record.GetFieldByName("angle").get(), rotations.first, rotations.count);
  }
}

int64_t Transforms::count() const {
  return std::max({translations_.count, quaternions_.count, axes_.count, scales_.count, matrices_.count});
}

std::optional<Affine> Transforms::at(int64_t instance) const {
  std::optional<std::array<double, 4>> axis_angle;
  if (const float* axis = axes_.at(instance)) {
    axis_angle = {axis[0], axis[1], axis[2], *angles_.at(instance)};
  }
  const auto linear =
      composeLinear(axis_angle, quaternions_.numbers(instance), scales_.numbers(instance), matrices_.numbers(instance));
  if (!linear) {
    return std::nullopt;
  }
  return Affine{*linear, translations_.vector(instance).value_or(PJ::sdk::Vector3{})};
}

PJ::sdk::ColorRGBA toColor(uint32_t rgba) {
  return {
      static_cast<uint8_t>(rgba >> 24U), static_cast<uint8_t>(rgba >> 16U), static_cast<uint8_t>(rgba >> 8U),
      static_cast<uint8_t>(rgba)};
}

}  // namespace pj_rerun
