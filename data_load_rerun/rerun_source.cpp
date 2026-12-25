// SPDX-License-Identifier: MIT
#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <pj_base/builtin/frame_transforms_codec.hpp>
#include <pj_base/builtin/image_codec.hpp>
#include <pj_base/builtin/log_codec.hpp>
#include <pj_base/builtin/point_cloud_codec.hpp>
#include <pj_base/builtin/scene_entities_codec.hpp>
#include <pj_base/builtin/video_frame_codec.hpp>
#include <pj_base/sdk/data_source_patterns.hpp>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "object_convert.hpp"
#include "recording_index.hpp"
#include "rerun_dialog.hpp"
#include "scalar_fields.hpp"
#include "scene_convert.hpp"

namespace {

using namespace pj_rerun;
using ObjectType = PJ::sdk::BuiltinObjectType;

/// A kind of object topic. Depth images are images to PlotJuggler: it tells them by their encoding.
struct ObjectKind {
  ObjectType type;
  std::string_view suffix;
};
constexpr ObjectKind kImages{ObjectType::kImage, "/image"};
constexpr ObjectKind kDepthImages{ObjectType::kImage, "/depth"};
constexpr ObjectKind kPointClouds{ObjectType::kPointCloud, "/points"};
constexpr ObjectKind kShapes{ObjectType::kSceneEntities, "/shapes"};
constexpr ObjectKind kTransforms{ObjectType::kFrameTransforms, "/tf"};
constexpr ObjectKind kLogs{ObjectType::kLog, "/log"};

/// Archetypes imported as objects, with those of isSceneArchetype(): their components are pixels, points and text, not
/// series.
constexpr std::string_view kObjectArchetypes[] = {
    "Image:", "EncodedImage:", "DepthImage:", "Points3D:", "VideoStream:", "TextLog:"};
/// Archetypes that only style the Rerun viewer, or clear what it shows.
constexpr std::string_view kStyleArchetypes[] = {"SeriesLines:", "SeriesPoints:", "Clear:", "CoordinateFrame:"};
/// Archetypes that Rerun draws and PlotJuggler does not. The README lists them.
constexpr std::string_view kNotShown[] = {"Arrows2D",       "AssetAudio",   "AssetVideo",        "BarChart",
                                          "Boxes2D",        "Ellipses2D",   "EncodedDepthImage", "GaussianSplats3D",
                                          "GeoLineStrings", "GeoPoints",    "GraphEdges",        "GraphNodes",
                                          "GridMap",        "LineStrips2D", "Points2D",          "SegmentationImage",
                                          "Tensor",         "TextDocument", "Volume3D",          "VoxelGridMap"};

bool startsWith(std::string_view text, std::string_view prefix) {
  return text.substr(0, prefix.size()) == prefix;
}

bool isPlottable(const std::string& name, const ComponentInfo& info) {
  const auto matches = [&](std::string_view prefix) { return startsWith(name, prefix); };
  return !info.leaves.empty() && info.max_instances > 0 && info.component_type != "rerun.components.Color" &&
         !isSceneArchetype(name) && std::none_of(std::begin(kObjectArchetypes), std::end(kObjectArchetypes), matches) &&
         std::none_of(std::begin(kStyleArchetypes), std::end(kStyleArchetypes), matches);
}

std::string parentPath(const std::string& path) {
  const size_t slash = path.rfind('/');
  return slash == 0 || slash == std::string::npos ? "/" : path.substr(0, slash);
}

/// Rerun names the implicit frame of entity /a/b "tf#/a/b"; here the entity path itself is the frame.
std::string frameName(const std::string& name) {
  constexpr std::string_view kImplicit = "tf#";
  if (!startsWith(name, kImplicit)) {
    return name;
  }
  std::string path = name.substr(kImplicit.size());
  return path.empty() || path.front() != '/' ? "/" + path : path;
}

/// A component value that later rows keep using until it is logged again. As in Rerun, a static value always wins.
struct Latest {
  std::optional<RowView> row;

  void update(const RowView& view, std::string_view component) {
    if (row && row->is_static && !view.is_static) {
      return;
    }
    const ComponentColumn* column = view.chunk->component(component);
    if (column != nullptr && !column->data->IsNull(view.row)) {
      row = view;
    }
  }
  [[nodiscard]] const ComponentColumn* column(std::string_view component) const {
    return row ? row->chunk->component(component) : nullptr;
  }
  [[nodiscard]] int64_t index() const {
    return row ? row->row : 0;
  }
};

/// Where a component value lies in the file: what a lazy object keeps instead of the decoded chunk.
struct Location {
  ChunkRef ref;
  int64_t row = 0;

  static Location of(const Latest& latest) {
    return {latest.row->ref, latest.row->row};
  }
};

/// The latest value of each component of an object that several of them make up.
struct Snapshot {
  std::map<std::string, Latest> latest;
  std::string frame;  ///< Of the last object pushed.
};

class RerunSource : public PJ::FileSourceBase {
 public:
  PJ_borrowed_dialog_t getDialog() override {
    return PJ::borrowDialog(dialog_);
  }

  uint64_t extraCapabilities() const override {
    // Delegated ingest is for video only: the host decodes video streams through a parser binding.
    return PJ::kCapabilityDirectIngest | PJ::kCapabilityDelegatedIngest | PJ::kCapabilityHasDialog;
  }

  std::string saveConfig() const override {
    return dialog_.saveConfig();
  }

  PJ::Status loadConfig(std::string_view config_json) override {
    if (!dialog_.loadConfig(config_json)) {
      return PJ::unexpected(std::string("invalid config JSON"));
    }
    return PJ::okStatus();
  }

  PJ::Status importData() override {
    warnings_.clear();
    object_topic_names_.clear();
    stopped_ = false;
    if (dialog_.filepath().empty()) {
      return PJ::unexpected(std::string("no filepath configured"));
    }
    index_ = dialog_.index();
    if (index_ == nullptr) {
      return PJ::unexpected("cannot read " + dialog_.filepath() + ": " + dialog_.error());
    }
    for (const auto& problem : index_->problems) {
      warn(problem);
    }
    if (const auto* timeline = dialog_.timeline()) {
      timeline_ = *timeline;
    } else {
      timeline_ = TimelineInfo{};
    }
    if (objectWriteHost() == nullptr) {
      warn("the host has no object store: only the plottable values are loaded");
    }

    uint64_t total = 0;
    for (const auto& recording : index_->recordings) {
      total += recording.entities.size();
    }
    (void)runtimeHost().progressStart("Importing Rerun recording", total, true);
    uint64_t done = 0;
    for (const auto& recording : index_->recordings) {
      // Entity paths repeat across the recordings of one file.
      prefix_ = index_->recordings.size() > 1 ? recording.id : std::string{};
      frames_with_transform_.clear();
      static_time_ = startOf(recording);
      readClasses(recording);
      for (const auto& [path, entity] : recording.entities) {
        if (auto status = importEntity(path, entity); !status) {
          return status;
        }
        if (stopped_ || !runtimeHost().progressUpdate(++done) || runtimeHost().isStopRequested()) {
          // Not an error: the host's "Stop and Keep" flushes what was imported so far.
          report();
          return pushEntityTree(recording, path);
        }
      }
      if (!recording.entities.empty()) {
        if (auto status = pushEntityTree(recording, recording.entities.rbegin()->first); !status) {
          return status;
        }
      }
    }
    report();
    return PJ::okStatus();
  }

 private:
  /// The time given to the static data of a recording. Placed where the recording starts, it holds from there on:
  /// PlotJuggler keeps the last sample before the cursor.
  [[nodiscard]] PJ::Timestamp startOf(const RecordingInfo& recording) const {
    std::optional<int64_t> first;
    for (const auto& [path, entity] : recording.entities) {
      for (const auto& chunk : entity.chunks) {
        if (const auto range = chunk.time_ranges.find(timeline_.name); range != chunk.time_ranges.end()) {
          first = std::min(first.value_or(range->second.first), range->second.first);
        }
      }
    }
    return first.value_or(timeline_.min) * timeline_.scale();
  }

  // ---- warnings: one per cause, however many rows it affects ----

  void warn(const std::string& cause) {
    ++warnings_[cause];
  }
  void report() {
    for (const auto& [cause, count] : warnings_) {
      runtimeHost().reportMessage(
          PJ::DataSourceMessageLevel::kWarning,
          "Rerun: " + cause + (count > 1 ? " (" + std::to_string(count) + " times)" : ""));
    }
  }

  // ---- one entity ----

  struct EntityState {
    std::string path;
    std::string topic;
    Latest frame;
    Latest image, image_format, encoded_image;
    Latest depth, depth_format, depth_meter;
    Snapshot cloud;
    Snapshot shapes;
    bool has_shapes = false;
    std::shared_ptr<const ClassTable> classes;
    Latest video_codec;
    bool has_static_transform = false;
    std::optional<PJ::ParserBindingHandle> video_binding;
    std::map<std::string_view, PJ::sdk::ObjectTopicHandle> object_topics;  ///< By suffix of the kind.
  };

  /// A column of the scalar topic: one component, `count` instances, all of its leaves.
  struct ScalarColumn {
    std::vector<LeafSpec> leaves;
    std::vector<PJ::sdk::FieldHandle> fields;  ///< [instance * leaves.size() + leaf]
  };

  PJ::Status importEntity(const std::string& path, const EntityInfo& entity) {
    EntityState state;
    state.path = path;
    state.topic = prefix_ + path;
    state.classes = classesOf(path);
    std::set<std::string_view> archetypes;
    for (const auto& [name, info] : entity.components) {
      state.has_shapes = state.has_shapes || sceneRole(name) == SceneRole::kPrimary;
      archetypes.insert(std::string_view(name).substr(0, name.find(':')));
    }
    for (const auto archetype : kNotShown) {
      if (archetypes.count(archetype) > 0) {
        warn(std::string(archetype) + " of " + state.topic + " is not shown");
      }
    }

    std::map<std::string, ScalarColumn> columns;
    PJ::sdk::TopicHandle topic{};
    if (auto status = planScalars(state, entity, topic, columns); !status) {
      return status;
    }

    PJ::Status status = PJ::okStatus();
    std::shared_ptr<const Chunk> current;
    std::vector<std::pair<const ComponentColumn*, const ScalarColumn*>> bound;
    std::vector<LeafReader> readers;
    std::vector<PJ::sdk::BoundFieldValue> values;
    uint64_t visited = 0;

    const auto result = walkEntity(entity, *index_->reader, timeline_, static_time_, [&](const RowView& view) {
      if (++visited % 1024 == 0 && runtimeHost().isStopRequested()) {
        stopped_ = true;
        return false;
      }
      if (view.chunk != current) {
        current = view.chunk;
        bound.clear();
        readers.clear();
        for (const auto& component : current->components) {
          const auto planned = columns.find(component.name);
          if (planned == columns.end()) {
            continue;
          }
          if (leafSpecs(*component.data->value_type(), component.component_type) != planned->second.leaves) {
            warn("component " + component.name + " of " + state.topic + " changes type; the later type is skipped");
            continue;
          }
          bound.emplace_back(&component, &planned->second);
          readers.emplace_back(component.data->values());
        }
      }
      values.clear();
      for (size_t c = 0; c < bound.size(); ++c) {
        const auto& [component, column] = bound[c];
        const int64_t count = component->count(view.row);
        const int64_t first = count > 0 ? component->data->value_offset(view.row) : 0;
        for (int64_t instance = 0; instance < count; ++instance) {
          for (size_t leaf = 0; leaf < column->leaves.size(); ++leaf) {
            const auto value = readers[c].value(leaf, first + instance);
            if (!PJ::sdk::isNull(value)) {
              values.push_back({column->fields[static_cast<size_t>(instance) * column->leaves.size() + leaf], value});
            }
          }
        }
      }
      if (!values.empty()) {
        status = writeHost().appendBoundRecord(
            topic, view.time, PJ::Span<const PJ::sdk::BoundFieldValue>(values.data(), values.size()));
      }
      if (status) {
        status = importObjects(state, view);
      }
      return static_cast<bool>(status);
    });
    if (objectWriteHost() != nullptr) {
      if (state.image.row && !state.image_format.row) {
        warn("images of " + state.topic + " have no format: skipped");
      }
      if (state.depth.row && !state.depth_format.row) {
        warn("depth images of " + state.topic + " have no format: skipped");
      }
    }
    if (result.rows_without_timeline > 0) {
      warnings_["rows not logged on timeline '" + timeline_.name + "' are not loaded"] += result.rows_without_timeline;
    }
    if (result.unreadable_chunks > 0) {
      warnings_["unreadable chunk"] += result.unreadable_chunks;
    }
    return status;
  }

  /// Declares the series of an entity up front, so that their names do not depend on the row order.
  PJ::Status planScalars(
      const EntityState& state, const EntityInfo& entity, PJ::sdk::TopicHandle& topic,
      std::map<std::string, ScalarColumn>& columns) {
    for (const auto& [name, info] : entity.components) {
      if (!isPlottable(name, info)) {
        continue;
      }
      const auto instances = static_cast<size_t>(info.max_instances);
      if (instances * info.leaves.size() > static_cast<size_t>(dialog_.maxArraySize())) {
        warn(
            "component " + name + " of " + state.topic + " has " + std::to_string(instances * info.leaves.size()) +
            " values, more than the limit: not plotted");
        continue;
      }
      if (columns.empty()) {
        auto handle = writeHost().ensureTopic(state.topic);
        if (!handle) {
          return PJ::unexpected(handle.error());
        }
        topic = *handle;
      }
      const std::string base = fieldBaseName(name);
      const auto names = startsWith(name, "Scalars:") ? seriesNames(entity, instances) : std::vector<std::string>{};
      ScalarColumn column{.leaves = info.leaves, .fields = {}};
      for (size_t instance = 0; instance < instances; ++instance) {
        std::string field = base;
        if (!names.empty()) {
          field = names[instance];
        } else if (instances > 1) {
          field += "[" + std::to_string(instance) + "]";
        }
        for (const auto& leaf : info.leaves) {
          auto handle = writeHost().ensureField(topic, field + leaf.suffix, leaf.type);
          if (!handle) {
            return PJ::unexpected(handle.error());
          }
          column.fields.push_back(*handle);
        }
      }
      columns.emplace(name, std::move(column));
    }
    return PJ::okStatus();
  }

  /// The names given to the plotted lines, when they are static and tell all `count` of them apart.
  std::vector<std::string> seriesNames(const EntityInfo& entity, size_t count) {
    for (const char* component : {"SeriesLines:names", "SeriesPoints:names"}) {
      if (entity.components.count(component) == 0) {
        continue;
      }
      Latest latest;
      for (const auto& info : entity.chunks) {
        if (!info.is_static) {
          continue;
        }
        if (auto chunk = index_->reader->read(info.ref)) {
          for (int64_t row = 0; row < (*chunk)->rows; ++row) {
            latest.update({*chunk, info.ref, row, true, static_time_}, component);
          }
        }
      }
      const ComponentColumn* column = latest.column(component);
      if (column == nullptr || column->count(latest.index()) != static_cast<int64_t>(count) ||
          column->data->value_type()->id() != arrow::Type::STRING) {
        continue;
      }
      const auto& strings = static_cast<const arrow::StringArray&>(*column->data->values());
      std::vector<std::string> names;
      for (size_t i = 0; i < count; ++i) {
        names.push_back(strings.GetString(column->data->value_offset(latest.index()) + static_cast<int64_t>(i)));
      }
      const std::set<std::string> distinct(names.begin(), names.end());
      if (distinct.size() == count && distinct.count("") == 0) {
        return names;
      }
    }
    return {};
  }

  // ---- objects ----

  PJ::Status importObjects(EntityState& state, const RowView& view) {
    state.frame.update(view, "CoordinateFrame:frame");
    if (auto status = importTransform(state, view); !status) {
      return status;
    }
    if (auto status = importLog(state, view); !status) {
      return status;
    }
    if (auto status = importImage(state, view); !status) {
      return status;
    }
    if (auto status = importDepth(state, view); !status) {
      return status;
    }
    if (auto status = importPoints(state, view); !status) {
      return status;
    }
    if (auto status = importShapes(state, view); !status) {
      return status;
    }
    return importVideo(state, view);
  }

  /// True when `latest` was just set by `view`, i.e. the row logs that component and it is not shadowed.
  static bool isNew(const Latest& latest, const RowView& view) {
    return latest.row && latest.row->chunk == view.chunk && latest.row->row == view.row;
  }

  /// Whether an image that does not fit its format is worth a warning. A format logged ahead of the buffer it describes
  /// does not fit the previous one: that is no loss.
  static bool warnsOfMisfit(
      const EntityState& state, const Latest& buffer, const ObjectKind& kind, const RowView& view) {
    return isNew(buffer, view) || state.object_topics.count(kind.suffix) == 0;
  }

  /// The id PlotJuggler gets for a frame of the current recording, from an entity path or a Rerun frame name. Every
  /// frame id goes through here: the recordings of one file must not share a transform tree.
  [[nodiscard]] std::string frameId(const std::string& name) const {
    std::string frame = frameName(name);
    if (prefix_.empty()) {
      return frame;
    }
    // The named frame "map" is not the entity "/map".
    return prefix_ + (startsWith(frame, "/") ? "" : ":") + frame;
  }

  /// The frame an entity's data is in: its own path unless a CoordinateFrame names another.
  [[nodiscard]] std::string frameOf(const EntityState& state) const {
    return frameId(readString(state.frame.column("CoordinateFrame:frame"), state.frame.index()).value_or(state.path));
  }

  /// Names the object topic of an entity: its path, with a suffix for transforms (which often accompany something else)
  /// and for a second type of object. No two topics may share a name.
  std::string objectTopicName(const EntityState& state, std::string_view suffix, bool always) {
    std::string name = state.topic;
    if (always || object_topic_names_.count(name) > 0) {
      name += suffix;
    }
    while (!object_topic_names_.insert(name).second) {
      name += "_";
    }
    return name;
  }

  PJ::Expected<PJ::sdk::ObjectTopicHandle> objectTopic(EntityState& state, const ObjectKind& kind) {
    if (const auto it = state.object_topics.find(kind.suffix); it != state.object_topics.end()) {
      return it->second;
    }
    PJ::sdk::ObjectTopicMetadataBuilder metadata;
    if (kind.type == ObjectType::kImage) {
      // Without it PlotJuggler takes the entries for bare JPEG files.
      metadata.string("image_codec", "pj_image_v1");
    }
    const auto name = objectTopicName(state, kind.suffix, kind.type == ObjectType::kFrameTransforms);
    auto handle = objectWriteHost()->registerTopic(name, kind.type, std::move(metadata));
    if (handle) {
      state.object_topics.emplace(kind.suffix, *handle);
    }
    return handle;
  }

  PJ::Status pushNow(
      EntityState& state, const ObjectKind& kind, PJ::Timestamp time, const std::vector<uint8_t>& payload) {
    auto topic = objectTopic(state, kind);
    if (!topic) {
      return PJ::unexpected(topic.error());
    }
    return objectWriteHost()->pushOwned(*topic, time, PJ::Span<const uint8_t>(payload.data(), payload.size()));
  }

  template <typename Fetch>
  PJ::Status pushLater(EntityState& state, const ObjectKind& kind, PJ::Timestamp time, Fetch&& fetch) {
    auto topic = objectTopic(state, kind);
    if (!topic) {
      return PJ::unexpected(topic.error());
    }
    return objectWriteHost()->pushLazy(*topic, time, std::forward<Fetch>(fetch));
  }

  PJ::Status importTransform(EntityState& state, const RowView& view) {
    if (objectWriteHost() == nullptr) {
      return PJ::okStatus();
    }
    const auto transform = readTransform(*view.chunk, view.row);
    if (!transform) {
      return PJ::okStatus();
    }
    if (!view.is_static && state.has_static_transform) {
      return PJ::okStatus();  // shadowed, as in Rerun
    }
    state.has_static_transform = view.is_static;
    if (transform->lost_scale) {
      warn("transforms of " + state.topic + " also scale: only their rotation and translation are used");
    }
    PJ::sdk::FrameTransform edge;
    edge.timestamp_ns = view.time;
    edge.child_frame_id = frameId(transform->child_frame.value_or(state.path));
    edge.parent_frame_id = frameId(transform->parent_frame.value_or(parentPath(state.path)));
    edge.translation = transform->translation;
    edge.rotation = transform->rotation;
    if (edge.child_frame_id == edge.parent_frame_id) {
      return PJ::okStatus();  // on the root entity: there is nothing above it to relate to
    }
    frames_with_transform_.insert(edge.child_frame_id);
    return pushNow(state, kTransforms, view.time, PJ::serializeFrameTransforms({.transforms = {edge}}));
  }

  PJ::Status importLog(EntityState& state, const RowView& view) {
    if (objectWriteHost() == nullptr) {
      return PJ::okStatus();
    }
    auto text = readString(view.chunk->component("TextLog:text"), view.row);
    if (!text) {
      return PJ::okStatus();
    }
    PJ::sdk::Log log;
    log.timestamp_ns = view.time;
    log.message = std::move(*text);
    log.source = state.path;
    log.level = logLevel(readString(view.chunk->component("TextLog:level"), view.row).value_or(""));
    return pushNow(state, kLogs, view.time, PJ::serializeLog(log));
  }

  PJ::Status importImage(EntityState& state, const RowView& view) {
    state.image_format.update(view, "Image:format");
    state.image.update(view, "Image:buffer");
    state.encoded_image.update(view, "EncodedImage:blob");
    if (objectWriteHost() == nullptr) {
      return PJ::okStatus();
    }

    // The buffer and its format can come in separate rows, in either order.
    if (state.image.row && state.image_format.row && (isNew(state.image, view) || isNew(state.image_format, view))) {
      const auto pixels = readBlob(state.image.column("Image:buffer"), state.image.index());
      const auto format = readImageFormat(state.image_format.column("Image:format"), state.image_format.index());
      if (pixels && format && makeImage(*format, *pixels)) {
        return pushLater(
            state, kImages, view.time,
            [reader = index_->reader, at = Location::of(state.image), format = *format, time = view.time,
             frame = frameOf(state)]() -> std::vector<uint8_t> {
              const auto chunk = reader->read(at.ref);
              const auto bytes = chunk ? readBlob((*chunk)->component("Image:buffer"), at.row) : std::nullopt;
              auto image = bytes ? makeImage(format, *bytes) : std::nullopt;
              if (!image) {
                return {};
              }
              image->timestamp_ns = time;
              image->frame_id = frame;
              return PJ::serializeImage(*image);
            });
      }
      if (pixels && warnsOfMisfit(state, state.image, kImages, view)) {
        warn("images of " + state.topic + " have a pixel format that is not supported: skipped");
      }
    }

    if (isNew(state.encoded_image, view)) {
      const auto bytes = readBlob(state.encoded_image.column("EncodedImage:blob"), view.row);
      const auto encoding = bytes ? sniffImageEncoding(*bytes) : std::nullopt;
      if (encoding) {
        return pushLater(
            state, kImages, view.time,
            [reader = index_->reader, at = Location::of(state.encoded_image), encoding = *encoding, time = view.time,
             frame = frameOf(state)]() -> std::vector<uint8_t> {
              const auto chunk = reader->read(at.ref);
              const auto blob = chunk ? readBlob((*chunk)->component("EncodedImage:blob"), at.row) : std::nullopt;
              if (!blob) {
                return {};
              }
              PJ::sdk::Image image;
              image.encoding = encoding;
              image.data = *blob;
              image.timestamp_ns = time;
              image.frame_id = frame;
              return PJ::serializeImage(image);
            });
      }
      if (bytes) {
        warn("images of " + state.topic + " are neither JPEG nor PNG: skipped");
      }
    }
    return PJ::okStatus();
  }

  PJ::Status importDepth(EntityState& state, const RowView& view) {
    state.depth_format.update(view, "DepthImage:format");
    state.depth_meter.update(view, "DepthImage:meter");
    state.depth.update(view, "DepthImage:buffer");
    if (objectWriteHost() == nullptr || !state.depth.row || !state.depth_format.row ||
        (!isNew(state.depth, view) && !isNew(state.depth_format, view) && !isNew(state.depth_meter, view))) {
      return PJ::okStatus();
    }
    const auto pixels = readBlob(state.depth.column("DepthImage:buffer"), state.depth.index());
    const auto format = readImageFormat(state.depth_format.column("DepthImage:format"), state.depth_format.index());
    const auto meter = readNumber(state.depth_meter.column("DepthImage:meter"), state.depth_meter.index());
    if (!pixels) {
      return PJ::okStatus();
    }
    if (!format || !isDepthSupported(*format, pixels->size())) {
      if (warnsOfMisfit(state, state.depth, kDepthImages, view)) {
        warn("depth images of " + state.topic + " have a format that is not supported: skipped");
      }
      return PJ::okStatus();
    }
    return pushLater(
        state, kDepthImages, view.time,
        [reader = index_->reader, at = Location::of(state.depth), format = *format, meter, time = view.time,
         frame = frameOf(state)]() -> std::vector<uint8_t> {
          const auto chunk = reader->read(at.ref);
          const auto bytes = chunk ? readBlob((*chunk)->component("DepthImage:buffer"), at.row) : std::nullopt;
          std::vector<uint8_t> converted;
          auto depth = bytes ? makeDepthImage(format, meter, *bytes, converted) : std::nullopt;
          if (!depth) {
            return {};
          }
          depth->timestamp_ns = time;
          depth->frame_id = frame;
          return PJ::serializeImage(*depth);
        });
  }

  /// Pushes the complete object that `snapshot` describes, if `view` changed a component of it or moved it to another
  /// frame. `convert` makes the payload out of the components and the frame.
  template <typename Convert>
  PJ::Status pushSnapshot(
      EntityState& state, Snapshot& snapshot, const ObjectKind& kind, const RowView& view, Convert&& convert) {
    const bool changed = std::any_of(
        snapshot.latest.begin(), snapshot.latest.end(), [&](const auto& entry) { return isNew(entry.second, view); });
    if (!changed && !isNew(state.frame, view)) {
      return PJ::okStatus();
    }
    const std::string frame = frameOf(state);
    if (!changed && frame == snapshot.frame) {
      return PJ::okStatus();
    }
    snapshot.frame = frame;
    std::vector<std::pair<std::string, Location>> locations;
    for (const auto& [component, latest] : snapshot.latest) {
      if (latest.row) {
        locations.emplace_back(component, Location::of(latest));
      }
    }
    return pushLater(
        state, kind, view.time,
        [reader = index_->reader, locations = std::move(locations), frame,
         convert = std::forward<Convert>(convert)]() -> std::vector<uint8_t> {
          std::vector<std::shared_ptr<const Chunk>> chunks;  // the rows borrow them
          ComponentRows rows;
          for (const auto& [component, at] : locations) {
            if (auto chunk = reader->read(at.ref)) {
              rows[component] = {(*chunk)->component(component), at.row};
              chunks.push_back(std::move(*chunk));
            }
          }
          return convert(rows, frame);
        });
  }

  PJ::Status importPoints(EntityState& state, const RowView& view) {
    static const std::string kPositions = "Points3D:positions";
    static const std::string kColors = "Points3D:colors";
    state.cloud.latest[kPositions].update(view, kPositions);
    state.cloud.latest[kColors].update(view, kColors);
    if (objectWriteHost() == nullptr || !state.cloud.latest[kPositions].row) {
      return PJ::okStatus();
    }
    return pushSnapshot(state, state.cloud, kPointClouds, view, [](ComponentRows& rows, const std::string& frame) {
      const ComponentRow positions = rows[kPositions];
      const ComponentRow colors = rows[kColors];
      std::vector<uint8_t> storage;
      auto cloud = makePointCloud(positions.column, positions.row, colors.column, colors.row, storage);
      if (!cloud) {
        return std::vector<uint8_t>{};
      }
      // Unstamped: PlotJuggler places a stamped cloud where its frame was at the stamp, Rerun where it is at the
      // cursor.
      cloud->timestamp_ns = 0;
      cloud->frame_id = frame;
      return PJ::serializePointCloud(*cloud);
    });
  }

  PJ::Status importShapes(EntityState& state, const RowView& view) {
    if (objectWriteHost() == nullptr || !state.has_shapes) {
      return PJ::okStatus();
    }
    auto& latest = state.shapes.latest;
    const auto isPose = [](const auto& entry) { return sceneRole(entry.first) == SceneRole::kPose; };
    const auto& components = view.chunk->components;
    const bool poses_are_fixed = !view.is_static && std::any_of(latest.begin(), latest.end(), [&](const auto& entry) {
      return isPose(entry) && entry.second.row->is_static;
    });
    // Instance poses are replaced as a whole: a row with only a rotation resets the translation.
    if (!poses_are_fixed && std::any_of(components.begin(), components.end(), [&](const auto& component) {
          return sceneRole(component.name) == SceneRole::kPose && !component.data->IsNull(view.row);
        })) {
      std::erase_if(latest, isPose);
    }
    for (const auto& component : components) {
      const SceneRole role = sceneRole(component.name);
      if (role == SceneRole::kNone || component.data->IsNull(view.row) ||
          (role == SceneRole::kPose && poses_are_fixed)) {
        continue;
      }
      if (!isReadable(component)) {
        warn("component " + component.name + " of " + state.topic + " has an unexpected type: ignored");
        continue;
      }
      latest[component.name].update(view, component.name);
    }
    if (std::none_of(latest.begin(), latest.end(), [](const auto& entry) {
          return sceneRole(entry.first) == SceneRole::kPrimary;
        })) {
      return PJ::okStatus();
    }
    return pushSnapshot(
        state, state.shapes, kShapes, view,
        [classes = state.classes, id = state.path](const ComponentRows& rows, const std::string& frame) {
          return PJ::serializeSceneEntities(makeSceneEntities(rows, *classes, id, frame));
        });
  }

  PJ::Status importVideo(EntityState& state, const RowView& view) {
    state.video_codec.update(view, "VideoStream:codec");
    if (!readBlob(view.chunk->component("VideoStream:sample"), view.row)) {
      return PJ::okStatus();
    }
    // Rerun's codec values are fourcc codes.
    static const std::map<uint32_t, std::string> kFormats = {
        {0x61766331, "h264"}, {0x68657631, "h265"}, {0x61763031, "av1"}};
    const auto codec = readNumber(state.video_codec.column("VideoStream:codec"), state.video_codec.index());
    const auto format = kFormats.find(static_cast<uint32_t>(codec.value_or(0)));
    if (format == kFormats.end()) {
      warn("the video codec of " + state.topic + " is not supported: skipped");
      return PJ::okStatus();
    }
    if (!state.video_binding) {
      const std::string video_topic = objectTopicName(state, "/video", false);
      auto binding = runtimeHost().ensureParserBinding(
          {.topic_name = video_topic,
           .parser_encoding = "protobuf",
           .type_name = PJ::kSchemaVideoFrame,
           .schema = {},
           .parser_config_json = {}});
      if (!binding) {
        // A host without the protobuf parser still gets everything else.
        warn("video of " + state.topic + " cannot be shown: " + binding.error());
        return PJ::okStatus();
      }
      state.video_binding = *binding;
    }
    return runtimeHost().pushMessage(
        *state.video_binding, view.time,
        [reader = index_->reader, at = Location{view.ref, view.row}, format = format->second, time = view.time,
         frame = frameOf(state)]() -> std::vector<uint8_t> {
          const auto chunk = reader->read(at.ref);
          const auto sample = chunk ? readBlob((*chunk)->component("VideoStream:sample"), at.row) : std::nullopt;
          if (!sample) {
            return {};
          }
          PJ::sdk::VideoFrame video;
          video.timestamp_ns = time;
          video.frame_id = frame;
          video.format = format;
          video.data = *sample;
          return PJ::serializeVideoFrame(video);
        });
  }

  // ---- relations between entities ----

  /// Collects the annotation contexts of a recording. One that changes over time counts with its last value.
  void readClasses(const RecordingInfo& recording) {
    constexpr const char* kContext = "AnnotationContext:context";
    classes_.clear();
    for (const auto& [path, entity] : recording.entities) {
      if (entity.components.count(kContext) == 0) {
        continue;
      }
      Latest context;
      (void)walkEntity(entity, *index_->reader, timeline_, static_time_, [&](const RowView& view) {
        context.update(view, kContext);
        return true;
      });
      if (context.row) {
        classes_[path] =
            std::make_shared<const ClassTable>(readAnnotationContext(context.column(kContext), context.index()));
      }
    }
  }

  /// The classes that apply to an entity: those logged on it or on its nearest ancestor. Never null.
  [[nodiscard]] std::shared_ptr<const ClassTable> classesOf(std::string path) const {
    for (;; path = parentPath(path)) {
      if (const auto it = classes_.find(path); it != classes_.end()) {
        return it->second;
      }
      if (path == "/") {
        return std::make_shared<const ClassTable>();
      }
    }
  }

  /// Rerun relates every entity to its parent; PlotJuggler only knows the transforms it is given. Links with an
  /// identity each entity that logs none, so that a cloud at /robot/lidar/points is found from /. Entities after
  /// `last_imported` are left out: whether they log a transform is not known yet.
  PJ::Status pushEntityTree(const RecordingInfo& recording, const std::string& last_imported) {
    if (objectWriteHost() == nullptr) {
      return PJ::okStatus();
    }
    PJ::sdk::FrameTransforms tree;
    std::set<std::string> linked;
    for (const auto& [entity_path, entity] : recording.entities) {
      if (entity_path > last_imported) {
        break;
      }
      const bool spatial = std::any_of(entity.components.begin(), entity.components.end(), [](const auto& component) {
        return startsWith(component.first, "Points3D:") || startsWith(component.first, "Transform3D:") ||
               startsWith(component.first, "DepthImage:") || startsWith(component.first, "Pinhole:") ||
               sceneRole(component.first) == SceneRole::kPrimary;
      });
      if (!spatial) {
        continue;
      }
      for (std::string path = entity_path; path != "/" && linked.insert(path).second; path = parentPath(path)) {
        if (frames_with_transform_.count(frameId(path)) == 0) {
          PJ::sdk::FrameTransform edge;
          edge.timestamp_ns = static_time_;
          edge.parent_frame_id = frameId(parentPath(path));
          edge.child_frame_id = frameId(path);
          tree.transforms.push_back(std::move(edge));
        }
      }
    }
    if (tree.empty()) {
      return PJ::okStatus();
    }
    auto topic = objectWriteHost()->registerTopic(prefix_ + "/_entity_tree", ObjectType::kFrameTransforms);
    if (!topic) {
      return PJ::unexpected(topic.error());
    }
    const auto payload = PJ::serializeFrameTransforms(tree);
    return objectWriteHost()->pushOwned(*topic, static_time_, PJ::Span<const uint8_t>(payload.data(), payload.size()));
  }

  RerunDialog dialog_;
  std::shared_ptr<const RecordingIndex> index_;
  TimelineInfo timeline_;
  PJ::Timestamp static_time_ = 0;
  std::string prefix_;
  std::set<std::string> frames_with_transform_;
  std::map<std::string, std::shared_ptr<const ClassTable>> classes_;  ///< By entity path, of the current recording.
  std::set<std::string> object_topic_names_;
  std::map<std::string, uint64_t> warnings_;
  bool stopped_ = false;
};

}  // namespace

PJ_DATA_SOURCE_PLUGIN(RerunSource, kRerunManifest)

PJ_DIALOG_PLUGIN(RerunDialog, kRerunManifest)
