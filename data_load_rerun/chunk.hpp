// SPDX-License-Identifier: MIT
#pragma once

#include <arrow/api.h>

#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <pj_base/expected.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rrd_file.hpp"

namespace pj_rerun {

enum class TimelineKind { kTimestamp, kDuration, kSequence };

/// One timeline of a chunk. Values are nanoseconds, or plain counts for kSequence.
struct TimeColumn {
  std::string name;
  TimelineKind kind = TimelineKind::kSequence;
  std::vector<int64_t> values;
};

/// One component column: per row, a list of instances (one per point, box, scalar, ...).
struct ComponentColumn {
  std::string name;            ///< "Transform3D:translation"; the bare name for a user-defined component.
  std::string component_type;  ///< "rerun.components.Translation3D"; empty for a user-defined component.
  std::shared_ptr<arrow::ListArray> data;

  /// Instances logged in `row`; 0 when the component was not logged there or was cleared.
  [[nodiscard]] int64_t count(int64_t row) const {
    return data->IsNull(row) ? 0 : data->value_length(row);
  }
};

/// The latest value of each component an object is made of, by component name. Borrows the chunks.
struct ComponentRow {
  const ComponentColumn* column = nullptr;
  int64_t row = 0;
};
using ComponentRows = std::map<std::string, ComponentRow, std::less<>>;

/// The high and low half of Rerun's 128-bit time-based id.
using RowId = std::pair<uint64_t, uint64_t>;

/// A decoded Rerun chunk: rows of one entity, normalized to the naming scheme of current Rerun versions.
struct Chunk {
  std::string entity_path;  ///< Always starts with '/'.
  int64_t rows = 0;
  std::vector<RowId> row_ids;         ///< Ordering them orders the log calls.
  std::vector<TimeColumn> timelines;  ///< Empty for static data.
  std::vector<ComponentColumn> components;

  [[nodiscard]] const TimeColumn* timeline(std::string_view name) const;
  [[nodiscard]] const ComponentColumn* component(std::string_view name) const;
};

/// Whether an entity path, which starts with '/', is short and shallow enough to be walked up segment by segment.
[[nodiscard]] bool isPathSupported(std::string_view path);

[[nodiscard]] PJ::Expected<Chunk> decodeChunk(const arrow::RecordBatch& batch);

/// Decodes chunks and keeps the few most recent: one chunk holds many rows (images, clouds) that viewers fetch one
/// after the other. Thread-safe.
class ChunkReader {
 public:
  explicit ChunkReader(std::shared_ptr<RrdFile> file) : file_(std::move(file)) {}

  [[nodiscard]] PJ::Expected<std::shared_ptr<const Chunk>> read(const ChunkRef& ref);
  /// The chunk, if it can still be read and holds `row`: the file may have been written again since `row` was found.
  /// Else nullptr.
  [[nodiscard]] std::shared_ptr<const Chunk> readRow(const ChunkRef& ref, int64_t row);

 private:
  static constexpr size_t kCapacity = 4;
  std::shared_ptr<RrdFile> file_;
  std::mutex mutex_;
  std::list<std::pair<uint64_t, std::shared_ptr<const Chunk>>> recent_;
};

}  // namespace pj_rerun
