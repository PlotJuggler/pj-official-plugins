// SPDX-License-Identifier: MIT
#include "relations.hpp"

#include <algorithm>
#include <iterator>
#include <tuple>
#include <utility>

#include "object_convert.hpp"

namespace pj_rerun {
namespace {

constexpr const char* kClear = "Clear:is_recursive";
constexpr const char* kContext = "AnnotationContext:context";
constexpr const char* kFrame = "CoordinateFrame:frame";

RowId idOf(const RowView& view) {
  return view.chunk->row_ids[static_cast<size_t>(view.row)];
}

/// The chunks of an entity that others depend on. The others can hold gigabytes of images.
EntityInfo sharedPart(const EntityInfo& entity) {
  EntityInfo out;
  std::copy_if(entity.chunks.begin(), entity.chunks.end(), std::back_inserter(out.chunks), [](const auto& chunk) {
    return chunk.is_shared;
  });
  return out;
}

}  // namespace

std::string parentPath(const std::string& path) {
  const size_t slash = path.rfind('/');
  return slash == 0 || slash == std::string::npos ? "/" : path.substr(0, slash);
}

void Latest::update(const RowView& view, std::string_view component) {
  if (row && row->is_static && !view.is_static) {
    return;
  }
  const ComponentColumn* column = view.chunk->component(component);
  if (column != nullptr && !column->data->IsNull(view.row)) {
    row = view;
  }
}

bool Latest::clear() {
  if (!row || row->is_static) {
    return false;
  }
  row.reset();
  return true;
}

bool isNew(const Latest& latest, const RowView& view) {
  return latest.row && latest.row->chunk == view.chunk && latest.row->row == view.row;
}

ComponentRows rowsOf(const LatestComponents& latest) {
  ComponentRows rows;
  for (const auto& [component, value] : latest) {
    rows[component] = {value.column(component), value.index()};
  }
  return rows;
}

bool updateTogether(
    LatestComponents& latest, const RowView& view, const std::function<bool(std::string_view)>& belongs) {
  const auto& components = view.chunk->components;
  const auto is_logged = [&](const ComponentColumn& c) { return belongs(c.name) && !c.data->IsNull(view.row); };
  if (std::none_of(components.begin(), components.end(), is_logged)) {
    return false;
  }
  if (!view.ref.keeps_unlogged) {
    if (!view.is_static && std::any_of(latest.begin(), latest.end(), [&](const auto& entry) {
          return belongs(entry.first) && entry.second.row->is_static;
        })) {
      return false;
    }
    std::erase_if(latest, [&](const auto& entry) { return belongs(entry.first); });
  }
  bool changed = false;
  for (const auto& component : components) {
    if (is_logged(component)) {
      Latest& value = latest[component.name];
      value.update(view, component.name);
      changed = changed || isNew(value, view);
    }
  }
  return changed;
}

Relations::Relations(
    const RecordingInfo& recording, ChunkReader& reader, const TimelineInfo& timeline, PJ::Timestamp static_time) {
  std::map<std::string, EntityInfo> shared;
  for (const auto& [path, entity] : recording.entities) {
    if (auto part = sharedPart(entity); !part.chunks.empty()) {
      shared.emplace(path, std::move(part));
    }
  }
  for (const auto& [path, entity] : shared) {
    Latest context;
    (void)walkEntity(entity, reader, timeline, static_time, [&, &entity_path = path](const RowView& view) {
      context.update(view, kContext);
      const auto recursive = readNumber(view.chunk->component(kClear), view.row);
      if (recursive) {
        (view.is_static ? static_clears_ : clears_)[entity_path].push_back({view.time, idOf(view), *recursive != 0});
      }
      return true;
    });
    if (context.row) {
      classes_[path] =
          std::make_shared<const ClassTable>(readAnnotationContext(context.column(kContext), context.index()));
    }
  }

  // A camera can be cleared, by an entity that comes after it.
  for (const auto& [path, entity] : shared) {
    const auto hidden = hiddenRowsOf(path);
    LatestComponents logged;  // of the current pinhole
    Latest frame;
    std::vector<PinholeChange> changes;
    const auto addChange = [&, &entity_path = path](PJ::Timestamp time, const RowId& id) {
      PinholeChange now{
          .time = time,
          .id = id,
          .pinhole = readPinhole(rowsOf(logged)),
          .entity = entity_path,
          .frame = readString(frame.column(kFrame), frame.index())};
      if (changes.empty() ? !logged.empty()
                          : now.pinhole != changes.back().pinhole || now.frame != changes.back().frame) {
        changes.push_back(std::move(now));
      }
    };
    (void)walkWithEvents(
        entity, reader, timeline, static_time, eventsOf(path, nullptr),
        [&](const RowView& view) {
          if (hidden(view)) {
            return true;
          }
          frame.update(view, kFrame);
          (void)updateTogether(logged, view, isPinholeComponent);
          addChange(view.time, view.is_static ? RowId{} : idOf(view));
          return true;
        },
        [&](const Event& clear) {
          std::erase_if(logged, [](auto& entry) { return entry.second.clear(); });
          frame.clear();
          addChange(clear.time, clear.id);
          return true;
        });
    if (!changes.empty()) {
      pinholes_[path] = std::move(changes);
    }
  }
}

std::shared_ptr<const ClassTable> Relations::classesOf(const std::string& path) const {
  const auto it = nearest(classes_, path);
  return it == classes_.end() ? std::make_shared<const ClassTable>() : it->second;
}

const std::vector<PinholeChange>* Relations::pinholesOf(const std::string& path) const {
  const auto it = nearest(pinholes_, path);
  return it == pinholes_.end() ? nullptr : &it->second;
}

template <typename Visit>
void Relations::forEachClear(
    const std::map<std::string, std::vector<ClearEvent>>& clears, const std::string& path, Visit&& visit) const {
  for (std::string from = path;; from = parentPath(from)) {
    if (const auto it = clears.find(from); it != clears.end()) {
      for (const ClearEvent& clear : it->second) {
        if (clear.recursive || from == path) {
          visit(clear);
        }
      }
    }
    if (from == "/") {
      return;
    }
  }
}

std::vector<Event> Relations::eventsOf(const std::string& path, const std::vector<PinholeChange>* pinholes) const {
  std::vector<Event> events;
  forEachClear(clears_, path, [&](const ClearEvent& clear) { events.push_back({clear.time, clear.id, nullptr}); });
  if (pinholes != nullptr) {
    for (const auto& change : *pinholes) {
      events.push_back({change.time, change.id, &change});
    }
  }
  std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
    return std::tie(a.time, a.id) < std::tie(b.time, b.id);
  });
  return events;
}

std::function<bool(const RowView&)> Relations::hiddenRowsOf(const std::string& path) const {
  std::optional<RowId> last;
  forEachClear(
      static_clears_, path, [&](const ClearEvent& clear) { last = std::max(last.value_or(clear.id), clear.id); });
  return [last](const RowView& view) { return last && (!view.is_static || idOf(view) < *last); };
}

WalkResult walkWithEvents(
    const EntityInfo& entity, ChunkReader& reader, const TimelineInfo& timeline, PJ::Timestamp static_time,
    const std::vector<Event>& events, const std::function<bool(const RowView&)>& visit,
    const std::function<bool(const Event&)>& apply) {
  auto next = events.begin();
  bool running = true;
  const auto result = walkEntity(entity, reader, timeline, static_time, [&](const RowView& view) {
    const RowId id = idOf(view);
    for (; !view.is_static && running && next != events.end() &&
           std::tie(next->time, next->id) <= std::tie(view.time, id);
         ++next) {
      running = apply(*next);
    }
    running = running && visit(view);
    return running;
  });
  for (; running && next != events.end(); ++next) {
    running = apply(*next);
  }
  return result;
}

}  // namespace pj_rerun
