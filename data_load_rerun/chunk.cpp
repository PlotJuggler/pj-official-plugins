// SPDX-License-Identifier: MIT
#include "chunk.hpp"

#include <algorithm>
#include <optional>

namespace pj_rerun {
namespace {

/// Metadata value of `key`. Rerun 0.23 wrote "rerun.entity_path"; later versions write "rerun:entity_path".
std::optional<std::string> metadataValue(
    const std::shared_ptr<const arrow::KeyValueMetadata>& metadata, const std::string& key) {
  if (metadata == nullptr) {
    return std::nullopt;
  }
  for (const char separator : {':', '.'}) {
    if (const int index = metadata->FindKey("rerun" + std::string(1, separator) + key); index >= 0) {
      return metadata->value(index);
    }
  }
  return std::nullopt;
}

/// "rerun.archetypes.Transform3D" -> "Transform3D".
std::string_view shortName(std::string_view name) {
  const size_t dot = name.rfind('.');
  return dot == std::string_view::npos ? name : name.substr(dot + 1);
}

uint64_t readBigEndian(const uint8_t* bytes) {
  uint64_t value = 0;
  for (size_t i = 0; i < 8; ++i) {
    value = (value << 8U) | bytes[i];
  }
  return value;
}

std::optional<TimeColumn> decodeTimeline(const arrow::Field& field, const arrow::Array& array) {
  TimeColumn column;
  column.name = metadataValue(field.metadata(), "index_name").value_or(field.name());
  // Rerun writes every time in nanoseconds.
  auto unit = arrow::TimeUnit::NANO;
  switch (array.type_id()) {
    case arrow::Type::INT64:
      column.kind = TimelineKind::kSequence;
      break;
    case arrow::Type::TIMESTAMP:
      column.kind = TimelineKind::kTimestamp;
      unit = static_cast<const arrow::TimestampType&>(*array.type()).unit();
      break;
    case arrow::Type::DURATION:
      column.kind = TimelineKind::kDuration;
      unit = static_cast<const arrow::DurationType&>(*array.type()).unit();
      break;
    default:
      return std::nullopt;
  }
  if (array.null_count() > 0 || unit != arrow::TimeUnit::NANO) {
    return std::nullopt;
  }
  const auto* raw = array.data()->GetValues<int64_t>(1);
  column.values.assign(raw, raw + array.length());
  return column;
}

/// Current versions name a component "Archetype:field" in its metadata. Rerun 0.23 stored the archetype, the field and
/// the component type under separate keys, the type under the "component" key.
std::optional<ComponentColumn> decodeComponent(const arrow::Field& field, const std::shared_ptr<arrow::Array>& array) {
  if (array->type_id() != arrow::Type::LIST) {
    return std::nullopt;
  }
  ComponentColumn column;
  column.data = std::static_pointer_cast<arrow::ListArray>(array);
  column.name = metadataValue(field.metadata(), "component").value_or(field.name());
  column.component_type = metadataValue(field.metadata(), "component_type").value_or(std::string{});
  if (const auto archetype_field = metadataValue(field.metadata(), "archetype_field")) {
    column.component_type = column.name;
    column.name = *archetype_field;
    if (const auto archetype = metadataValue(field.metadata(), "archetype")) {
      column.name = std::string(shortName(*archetype)) + ":" + *archetype_field;
    }
  }
  // Marker columns of 0.23/0.24 without data.
  if (column.data->value_type()->id() == arrow::Type::NA) {
    return std::nullopt;
  }
  return column;
}

}  // namespace

const TimeColumn* Chunk::timeline(std::string_view name) const {
  const auto it = std::find_if(timelines.begin(), timelines.end(), [&](const auto& t) { return t.name == name; });
  return it == timelines.end() ? nullptr : &*it;
}

const ComponentColumn* Chunk::component(std::string_view name) const {
  const auto it = std::find_if(components.begin(), components.end(), [&](const auto& c) { return c.name == name; });
  return it == components.end() ? nullptr : &*it;
}

bool isPathSupported(std::string_view path) {
  constexpr size_t kMaxLength = 1024;
  constexpr int64_t kMaxDepth = 64;
  return path.size() <= kMaxLength && std::count(path.begin(), path.end(), '/') <= kMaxDepth;
}

PJ::Expected<Chunk> decodeChunk(const arrow::RecordBatch& batch) {
  Chunk chunk;
  const auto entity = metadataValue(batch.schema()->metadata(), "entity_path");
  if (!entity) {
    return PJ::unexpected(std::string("chunk without an entity path"));
  }
  chunk.entity_path = entity->empty() || entity->front() != '/' ? "/" + *entity : *entity;
  if (!isPathSupported(chunk.entity_path)) {
    return PJ::unexpected("the entity path " + chunk.entity_path.substr(0, 40) + "... is too long or too deep");
  }
  chunk.rows = batch.num_rows();

  for (int i = 0; i < batch.num_columns(); ++i) {
    const auto& field = *batch.schema()->field(i);
    const auto& array = batch.column(i);
    const std::string kind = metadataValue(field.metadata(), "kind").value_or("data");
    if (kind == "control" || kind == "row_id") {
      if (array->type_id() == arrow::Type::FIXED_SIZE_BINARY) {
        const auto& ids = static_cast<const arrow::FixedSizeBinaryArray&>(*array);
        if (ids.byte_width() != 16) {
          return PJ::unexpected(std::string("unsupported row ids"));
        }
        chunk.row_ids.reserve(static_cast<size_t>(chunk.rows));
        for (int64_t row = 0; row < chunk.rows; ++row) {
          chunk.row_ids.emplace_back(readBigEndian(ids.GetValue(row)), readBigEndian(ids.GetValue(row) + 8));
        }
      }
    } else if (kind == "index" || kind == "time") {
      auto timeline = decodeTimeline(field, *array);
      if (!timeline) {
        return PJ::unexpected("unsupported timeline column: " + field.name());
      }
      chunk.timelines.push_back(std::move(*timeline));
    } else if (auto component = decodeComponent(field, array)) {
      chunk.components.push_back(std::move(*component));
    }
  }
  if (chunk.row_ids.size() != static_cast<size_t>(chunk.rows)) {
    return PJ::unexpected(std::string("chunk without row ids"));
  }
  return chunk;
}

PJ::Expected<std::shared_ptr<const Chunk>> ChunkReader::read(const ChunkRef& ref) {
  {
    const std::lock_guard lock(mutex_);
    for (auto it = recent_.begin(); it != recent_.end(); ++it) {
      if (it->first == ref.offset) {
        recent_.splice(recent_.begin(), recent_, it);
        return recent_.front().second;
      }
    }
  }
  auto batch = file_->readBatch(ref);
  if (!batch) {
    return PJ::unexpected(batch.error());
  }
  auto decoded = decodeChunk(**batch);
  if (!decoded) {
    return PJ::unexpected(decoded.error());
  }
  std::shared_ptr<const Chunk> chunk = std::make_shared<Chunk>(std::move(*decoded));
  const std::lock_guard lock(mutex_);
  recent_.emplace_front(ref.offset, chunk);
  if (recent_.size() > kCapacity) {
    recent_.pop_back();
  }
  return chunk;
}

std::shared_ptr<const Chunk> ChunkReader::readRow(const ChunkRef& ref, int64_t row) {
  auto chunk = read(ref);
  return chunk && row < (*chunk)->rows ? std::move(*chunk) : nullptr;
}

}  // namespace pj_rerun
