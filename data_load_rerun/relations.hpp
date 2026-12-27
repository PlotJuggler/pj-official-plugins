// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "class_colors.hpp"
#include "cloud_convert.hpp"
#include "recording_index.hpp"

/// What an entity takes from the others: annotation contexts, pinhole cameras and clears.
namespace pj_rerun {

[[nodiscard]] std::string parentPath(const std::string& path);

/// The entry of an entity or of its nearest ancestor that has one; end() when none has.
template <typename Value>
[[nodiscard]] typename std::map<std::string, Value>::const_iterator nearest(
    const std::map<std::string, Value>& by_path, std::string path) {
  for (;; path = parentPath(path)) {
    const auto it = by_path.find(path);
    if (it != by_path.end() || path == "/") {
      return it;
    }
  }
}

/// A component value that later rows keep using until it is logged again. As in Rerun, a static value always wins.
struct Latest {
  std::optional<RowView> row;

  void update(const RowView& view, std::string_view component);
  /// Forgets a value that a Clear removes: any but a static one. Returns whether there was one.
  bool clear();
  [[nodiscard]] const ComponentColumn* column(std::string_view component) const {
    return row ? row->chunk->component(component) : nullptr;
  }
  [[nodiscard]] int64_t index() const {
    return row ? row->row : 0;
  }
};

/// Whether `view` just set `latest`, i.e. the row logs that component and no static value hides it.
[[nodiscard]] bool isNew(const Latest& latest, const RowView& view);

/// The latest value of each component of something that several of them make up.
using LatestComponents = std::map<std::string, Latest>;
[[nodiscard]] ComponentRows rowsOf(const LatestComponents& latest);

/// Takes a row of a transform, instance pose or pinhole, whose components `belongs` accepts, into `latest`. The row
/// replaces the one before as a whole, or only the components it logs: see ChunkRef::keeps_unlogged. Returns whether it
/// changed something.
bool updateTogether(
    LatestComponents& latest, const RowView& view, const std::function<bool(std::string_view)>& belongs);

struct ClearEvent {
  PJ::Timestamp time = 0;
  RowId id;
  bool recursive = false;
};

/// The camera of an entity from a moment on.
struct PinholeChange {
  PJ::Timestamp time = 0;
  RowId id;
  std::optional<Pinhole> pinhole;
  std::string entity;                ///< The path of the entity with the camera.
  std::optional<std::string> frame;  ///< The name given by its CoordinateFrame.
};

/// Something that happens to an entity between its rows.
struct Event {
  PJ::Timestamp time = 0;
  RowId id;
  const PinholeChange* pinhole = nullptr;  ///< A Clear when null.
};

class Relations {
 public:
  Relations() = default;
  Relations(
      const RecordingInfo& recording, ChunkReader& reader, const TimelineInfo& timeline, PJ::Timestamp static_time);

  /// The classes that apply to an entity: those logged on it or on its nearest ancestor. One that changes over time
  /// counts with its last value. Never null.
  [[nodiscard]] std::shared_ptr<const ClassTable> classesOf(const std::string& path) const;
  /// The cameras over time of an entity or of its nearest ancestor that has one; nullptr when none has.
  [[nodiscard]] const std::vector<PinholeChange>* pinholesOf(const std::string& path) const;
  /// The clears of an entity and, unless it is null, the changes of its camera, in order.
  [[nodiscard]] std::vector<Event> eventsOf(const std::string& path, const std::vector<PinholeChange>* pinholes) const;
  /// Whether a static Clear hides a row of an entity. It hides all but the static rows logged after it.
  [[nodiscard]] std::function<bool(const RowView&)> hiddenRowsOf(const std::string& path) const;

 private:
  template <typename Visit>
  void forEachClear(
      const std::map<std::string, std::vector<ClearEvent>>& clears, const std::string& path, Visit&& visit) const;

  std::map<std::string, std::shared_ptr<const ClassTable>> classes_;
  std::map<std::string, std::vector<PinholeChange>> pinholes_;
  std::map<std::string, std::vector<ClearEvent>> clears_;
  std::map<std::string, std::vector<ClearEvent>> static_clears_;
};

/// walkEntity(), with each event applied before the first temporal row that comes after it. Either callback returns
/// false to stop.
WalkResult walkWithEvents(
    const EntityInfo& entity, ChunkReader& reader, const TimelineInfo& timeline, PJ::Timestamp static_time,
    const std::vector<Event>& events, const std::function<bool(const RowView&)>& visit,
    const std::function<bool(const Event&)>& apply);

}  // namespace pj_rerun
