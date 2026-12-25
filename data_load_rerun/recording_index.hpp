// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <pj_base/expected.hpp>
#include <string>
#include <vector>

#include "chunk.hpp"
#include "scalar_fields.hpp"

namespace pj_rerun {

struct TimelineInfo {
  std::string name;
  TimelineKind kind = TimelineKind::kSequence;
  uint64_t rows = 0;
  int64_t min = 0;
  int64_t max = 0;

  /// Nanoseconds per unit. A sequence has no time unit: one step becomes one second, so the time axis reads as the
  /// sequence number. A sequence too large for that (typically a raw nanosecond stamp) is taken as nanoseconds.
  [[nodiscard]] int64_t scale() const;
};

struct ChunkInfo {
  ChunkRef ref;
  uint64_t rows = 0;
  bool is_static = false;
  bool is_shared = false;  ///< Holds components that other entities depend on: see Relations.
  std::map<std::string, std::pair<int64_t, int64_t>> time_ranges;  ///< Per timeline, raw values.
};

struct ComponentInfo {
  std::string component_type;
  std::vector<LeafSpec> leaves;  ///< The plottable values of one instance; empty when there is none or are too many.
  uint64_t leaf_count = 0;       ///< Also when they are too many.
  int64_t max_instances = 0;
};

struct EntityInfo {
  std::vector<ChunkInfo> chunks;
  std::map<std::string, ComponentInfo> components;
};

struct RecordingInfo {
  std::string id;
  std::map<std::string, EntityInfo> entities;  ///< By entity path.
};

/// What a file holds, from one pass over its chunks. The dialog and the import both need it.
struct RecordingIndex {
  std::vector<RecordingInfo> recordings;
  std::vector<TimelineInfo> timelines;  ///< The default first.
  std::vector<std::string> problems;    ///< Damage found on the way, for the user.
  std::shared_ptr<ChunkReader> reader;

  [[nodiscard]] const TimelineInfo* timeline(const std::string& name) const;
};

[[nodiscard]] PJ::Expected<std::shared_ptr<const RecordingIndex>> buildIndex(const std::string& utf8_path);

/// One row of an entity, as visited by walkEntity().
struct RowView {
  std::shared_ptr<const Chunk> chunk;
  ChunkRef ref;
  int64_t row = 0;
  bool is_static = false;
  PJ::Timestamp time = 0;
};

struct WalkResult {
  uint64_t rows_without_timeline = 0;  ///< Temporal rows not logged on the chosen timeline.
  uint64_t unreadable_chunks = 0;
};

/// Decoded bytes that walkEntity() may hold to visit chunks whose times overlap.
inline constexpr uint64_t kOverlapBudget = uint64_t{256} << 20U;

/// Visits the rows of `entity` in log order: the static ones first, at `static_time`, then the others by time on
/// `timeline`, ties in the order they were logged. `visit` returns false to stop. Overlapping chunks larger than
/// `overlap_budget` together are not held: they are decoded again as their rows come up, which is slow when many
/// interleave.
WalkResult walkEntity(
    const EntityInfo& entity, ChunkReader& reader, const TimelineInfo& timeline, PJ::Timestamp static_time,
    const std::function<bool(const RowView&)>& visit, uint64_t overlap_budget = kOverlapBudget);

}  // namespace pj_rerun
