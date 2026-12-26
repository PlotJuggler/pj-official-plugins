// SPDX-License-Identifier: MIT
#include "recording_index.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <tuple>
#include <unordered_map>

namespace pj_rerun {
namespace {

constexpr int64_t kNanosPerSecond = 1'000'000'000;

/// Timelines the SDK adds by itself. Like the Rerun viewer, prefer one the user defined.
bool isBuiltinTimeline(const std::string& name) {
  return name == "log_time" || name == "log_tick";
}

/// Puts the default timeline first: defined by the user, on at least half as many rows as the most used one, carrying
/// real time, then on more rows.
void sortTimelines(std::vector<TimelineInfo>& timelines) {
  uint64_t most_rows = 0;
  for (const auto& timeline : timelines) {
    if (!isBuiltinTimeline(timeline.name)) {
      most_rows = std::max(most_rows, timeline.rows);
    }
  }
  const auto rank = [&](const TimelineInfo& t) {
    // The built-in ones cover every row: only their kind tells them apart.
    const bool builtin = isBuiltinTimeline(t.name);
    return std::tuple(
        builtin, !builtin && t.rows < most_rows - t.rows, static_cast<int>(t.kind),
        std::numeric_limits<uint64_t>::max() - t.rows, t.name);
  };
  std::sort(timelines.begin(), timelines.end(), [&](const auto& a, const auto& b) { return rank(a) < rank(b); });
}

void addComponents(const Chunk& chunk, EntityInfo& entity) {
  for (const auto& component : chunk.components) {
    auto [it, inserted] = entity.components.try_emplace(component.name);
    ComponentInfo& info = it->second;
    if (inserted) {
      info.component_type = component.component_type;
      info.leaves = leafSpecs(*component.data->value_type(), component.component_type);
      info.leaf_count = countLeaves(*component.data->value_type());
    }
    for (int64_t row = 0; row < chunk.rows; ++row) {
      info.max_instances = std::max(info.max_instances, component.count(row));
    }
  }
}

bool isShared(const Chunk& chunk) {
  return std::any_of(chunk.components.begin(), chunk.components.end(), [](const auto& component) {
    const std::string archetype = component.name.substr(0, component.name.find(':'));
    return archetype == "AnnotationContext" || archetype == "Clear" || archetype == "CoordinateFrame" ||
           archetype == "Pinhole";
  });
}

}  // namespace

int64_t TimelineInfo::scale() const {
  constexpr int64_t kMaxSteps = std::numeric_limits<int64_t>::max() / kNanosPerSecond;
  return kind == TimelineKind::kSequence && min >= -kMaxSteps && max <= kMaxSteps ? kNanosPerSecond : 1;
}

const TimelineInfo* RecordingIndex::timeline(const std::string& name) const {
  const auto it = std::find_if(timelines.begin(), timelines.end(), [&](const auto& t) { return t.name == name; });
  return it == timelines.end() ? nullptr : &*it;
}

PJ::Expected<std::shared_ptr<const RecordingIndex>> buildIndex(const std::string& utf8_path) {
  auto file = RrdFile::open(utf8_path);
  if (!file) {
    return PJ::unexpected(file.error());
  }
  auto index = std::make_shared<RecordingIndex>();
  index->reader = std::make_shared<ChunkReader>(*file);
  if (!(*file)->damage().empty()) {
    index->problems.push_back((*file)->damage() + "; the data before it is loaded");
  }

  std::unordered_map<std::string, size_t> recording_by_id;
  std::map<std::string, TimelineInfo> timelines;
  size_t unreadable = 0;
  std::string first_error;

  for (const auto& message : (*file)->chunks()) {
    if (message.store.is_blueprint) {
      continue;
    }
    auto chunk = index->reader->read(message.ref);
    if (!chunk) {
      if (unreadable++ == 0) {
        first_error = chunk.error();
      }
      continue;
    }
    // Rerun's own bookkeeping (recording name, start time).
    if ((*chunk)->rows == 0 || (*chunk)->entity_path.rfind("/__", 0) == 0) {
      continue;
    }

    const auto [recording, is_new] = recording_by_id.try_emplace(message.store.recording_id, index->recordings.size());
    if (is_new) {
      index->recordings.push_back({.id = message.store.recording_id, .entities = {}});
    }
    EntityInfo& entity = index->recordings[recording->second].entities[(*chunk)->entity_path];

    ChunkInfo info{
        .ref = message.ref,
        .rows = static_cast<uint64_t>((*chunk)->rows),
        .is_static = (*chunk)->timelines.empty(),
        .is_shared = isShared(**chunk),
        .time_ranges = {}};
    for (const auto& column : (*chunk)->timelines) {
      const auto [low, high] = std::minmax_element(column.values.begin(), column.values.end());
      info.time_ranges[column.name] = {*low, *high};
      auto [it, inserted] = timelines.try_emplace(
          column.name, TimelineInfo{.name = column.name, .kind = column.kind, .rows = 0, .min = *low, .max = *high});
      it->second.min = std::min(it->second.min, *low);
      it->second.max = std::max(it->second.max, *high);
      it->second.rows += column.values.size();
    }
    entity.chunks.push_back(std::move(info));
    addComponents(**chunk, entity);
  }

  if (unreadable > 0) {
    index->problems.push_back(std::to_string(unreadable) + " unreadable chunk(s) skipped: " + first_error);
  }
  for (auto& [name, timeline] : timelines) {
    index->timelines.push_back(std::move(timeline));
  }
  sortTimelines(index->timelines);
  return std::shared_ptr<const RecordingIndex>(std::move(index));
}

WalkResult walkEntity(
    const EntityInfo& entity, ChunkReader& reader, const TimelineInfo& timeline, PJ::Timestamp static_time,
    const std::function<bool(const RowView&)>& visit, uint64_t overlap_budget) {
  WalkResult result;
  const int64_t scale = timeline.scale();

  struct Planned {
    const ChunkInfo* info;
    int64_t low;
    int64_t high;
  };
  std::vector<Planned> statics;
  std::vector<Planned> temporal;
  for (const auto& info : entity.chunks) {
    if (info.is_static) {
      statics.push_back({&info, 0, 0});
    } else if (const auto range = info.time_ranges.find(timeline.name); range != info.time_ranges.end()) {
      temporal.push_back({&info, range->second.first, range->second.second});
    } else {
      result.rows_without_timeline += info.rows;
    }
  }
  std::stable_sort(temporal.begin(), temporal.end(), [](const auto& a, const auto& b) { return a.low < b.low; });

  // Chunks whose time ranges overlap are visited together. Over the budget only the keys of their rows are held, and
  // the reader's small cache bounds how many decoded chunks are alive.
  const auto visitGroup = [&](const Planned* begin, const Planned* end) {
    struct Position {
      PJ::Timestamp time;
      RowId id;
      const ChunkInfo* info;
      int64_t row;
    };
    uint64_t bytes = 0;
    for (const Planned* planned = begin; planned != end; ++planned) {
      // The uncompressed size is only set for compressed chunks.
      bytes += std::max(planned->info->ref.size, planned->info->ref.uncompressed_size);
    }
    const bool hold = bytes <= overlap_budget;
    std::unordered_map<const ChunkInfo*, std::shared_ptr<const Chunk>> held;
    std::vector<Position> order;
    for (const Planned* planned = begin; planned != end; ++planned) {
      const auto chunk = reader.read(planned->info->ref);
      if (!chunk) {
        ++result.unreadable_chunks;
        continue;
      }
      if (hold) {
        held.emplace(planned->info, *chunk);
      }
      const TimeColumn* times = planned->info->is_static ? nullptr : (*chunk)->timeline(timeline.name);
      for (int64_t row = 0; row < (*chunk)->rows; ++row) {
        const auto at = static_cast<size_t>(row);
        order.push_back(
            {times == nullptr ? static_time : times->values[at] * scale, (*chunk)->row_ids[at], planned->info, row});
      }
    }
    const auto earlier = [](const Position& a, const Position& b) {
      return std::tie(a.time, a.id) < std::tie(b.time, b.id);
    };
    if (!std::is_sorted(order.begin(), order.end(), earlier)) {
      std::stable_sort(order.begin(), order.end(), earlier);
    }
    const ChunkInfo* current = nullptr;
    std::shared_ptr<const Chunk> chunk;
    return std::all_of(order.begin(), order.end(), [&](const Position& position) {
      if (position.info != current) {
        current = position.info;
        if (hold) {
          chunk = held.at(current);
        } else if (auto again = reader.read(current->ref)) {
          chunk = std::move(*again);
        } else {
          chunk = nullptr;
          ++result.unreadable_chunks;
        }
      }
      // The file may have been written again since.
      return chunk == nullptr || position.row >= chunk->rows ||
             visit({chunk, position.info->ref, position.row, position.info->is_static, position.time});
    });
  };

  if (!statics.empty() && !visitGroup(statics.data(), statics.data() + statics.size())) {
    return result;
  }
  for (size_t begin = 0; begin < temporal.size();) {
    size_t end = begin + 1;
    int64_t high = temporal[begin].high;
    while (end < temporal.size() && temporal[end].low <= high) {
      high = std::max(high, temporal[end].high);
      ++end;
    }
    if (!visitGroup(temporal.data() + begin, temporal.data() + end)) {
      break;
    }
    begin = end;
  }
  return result;
}

}  // namespace pj_rerun
