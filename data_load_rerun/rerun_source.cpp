// SPDX-License-Identifier: MIT
#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <pj_base/builtin/frame_transforms_codec.hpp>
#include <pj_base/builtin/image_annotations_codec.hpp>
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

#include "annotation_convert.hpp"
#include "cloud_convert.hpp"
#include "object_convert.hpp"
#include "recording_index.hpp"
#include "relations.hpp"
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
constexpr ObjectKind kSegmentations{ObjectType::kImage, "/segmentation"};
constexpr ObjectKind kVideos{ObjectType::kVideoFrame, "/video"};
constexpr ObjectKind kPointClouds{ObjectType::kPointCloud, "/points"};
constexpr ObjectKind kDepthClouds{ObjectType::kPointCloud, "/cloud"};
constexpr ObjectKind kAnnotations{ObjectType::kImageAnnotations, "/annotations"};
constexpr ObjectKind kProjections{ObjectType::kImageAnnotations, "/projected"};
constexpr ObjectKind kShapes{ObjectType::kSceneEntities, "/shapes"};
constexpr ObjectKind kTransforms{ObjectType::kFrameTransforms, "/tf"};
constexpr ObjectKind kLogs{ObjectType::kLog, "/log"};

/// Archetypes imported as objects, with those of the component tables: their components are pixels, points and text,
/// not series.
constexpr std::string_view kObjectArchetypes[] = {
    "Image:", "EncodedImage:", "DepthImage:", "EncodedDepthImage:", "VideoStream:", "SegmentationImage:", "TextLog:"};
/// Archetypes that only style the Rerun viewer, or clear what it shows.
constexpr std::string_view kStyleArchetypes[] = {"SeriesLines:", "SeriesPoints:", "Clear:", "CoordinateFrame:"};
/// Archetypes that Rerun draws and PlotJuggler does not. The README lists them.
constexpr std::string_view kNotShown[] = {
    "AssetAudio", "AssetVideo", "BarChart", "Ellipses2D", "GaussianSplats3D", "GeoLineStrings", "GeoPoints",
    "GraphEdges", "GraphNodes", "GridMap",  "Tensor",     "TextDocument",     "Volume3D",       "VoxelGridMap"};

bool startsWith(std::string_view text, std::string_view prefix) {
  return text.substr(0, prefix.size()) == prefix;
}

bool isPlottable(const std::string& name, const ComponentInfo& info) {
  const auto matches = [&](std::string_view prefix) { return startsWith(name, prefix); };
  return info.leaf_count > 0 && info.max_instances > 0 && info.component_type != "rerun.components.Color" &&
         !sceneComponents().hasArchetypeOf(name) && !annotationComponents().hasArchetypeOf(name) &&
         !cloudComponents().hasArchetypeOf(name) &&
         std::none_of(std::begin(kObjectArchetypes), std::end(kObjectArchetypes), matches) &&
         std::none_of(std::begin(kStyleArchetypes), std::end(kStyleArchetypes), matches);
}

/// The kind of image that a component is the content of; nullptr when it is none.
const ObjectKind* imageKindOf(std::string_view component) {
  static const std::map<std::string_view, const ObjectKind*> kKinds = {
      {"Image:buffer", &kImages},
      {"EncodedImage:blob", &kImages},
      {"DepthImage:buffer", &kDepthImages},
      {"EncodedDepthImage:blob", &kDepthImages},
      {"SegmentationImage:buffer", &kSegmentations},
      {"VideoStream:sample", &kVideos}};
  const auto it = kKinds.find(component);
  return it == kKinds.end() ? nullptr : it->second;
}

/// Where a component value lies in the file: what a lazy object keeps instead of the decoded chunk.
struct Location {
  ChunkRef ref;
  int64_t row = 0;

  static Location of(const Latest& latest) {
    return {latest.row->ref, latest.row->row};
  }
};

/// Where the components of an object lie, by name.
using Locations = std::vector<std::pair<std::string, Location>>;

struct LocatedRows {
  std::vector<std::shared_ptr<const Chunk>> chunks;  ///< The rows borrow them.
  ComponentRows rows;
};

/// Reads the components that `wanted` accepts; nullopt when one can no longer be read.
template <typename Wanted>
std::optional<LocatedRows> readRows(ChunkReader& reader, const Locations& locations, Wanted&& wanted) {
  LocatedRows out;
  for (const auto& [component, at] : locations) {
    if (!wanted(component)) {
      continue;
    }
    auto chunk = reader.readRow(at.ref, at.row);
    if (chunk == nullptr) {
      return std::nullopt;
    }
    out.rows[component] = {chunk->component(component), at.row};
    out.chunks.push_back(std::move(chunk));
  }
  return out;
}

/// The last of `changes`, which are in order of time, until `time`; nullptr when there is none.
template <typename Change>
const Change* latestAt(const std::vector<Change>& changes, PJ::Timestamp time) {
  const auto after = std::upper_bound(
      changes.begin(), changes.end(), time, [](PJ::Timestamp t, const Change& change) { return t < change.time; });
  return after == changes.begin() ? nullptr : &*std::prev(after);
}

/// Whether an entity is `ancestor` or below it.
bool isWithin(const std::string& path, const std::string& ancestor) {
  return path == ancestor || ancestor == "/" || startsWith(path, ancestor + "/");
}

/// Whether a component is a shape made of lines, or places one. Without its fill mode a box is a wireframe.
bool isProjected(std::string_view component) {
  constexpr std::string_view kArchetypes[] = {"Boxes3D:", "LineStrips3D:", "Arrows3D:", "InstancePoses3D:"};
  return component != "Boxes3D:fill_mode" &&
         std::any_of(std::begin(kArchetypes), std::end(kArchetypes), [&](std::string_view archetype) {
           return startsWith(component, archetype);
         });
}

/// For one image, the bytes of shapes to look at and the bytes of lines to draw: few bytes of poses can repeat a shape
/// any number of times, and an entity can be repeated too.
constexpr size_t kMaxProjectedBytes = size_t{64} << 20U;

/// The 3D shapes of a recording and the frames they are in, over time: what a camera sees is made from it when shown.
struct SceneHistory {
  struct Edge {
    PJ::Timestamp time = 0;
    const std::string* parent = nullptr;      ///< In `parents`; null after a Clear, as if it was never placed.
    std::optional<Affine> parent_from_frame;  ///< Without one the frame is unrelated to its parent.
  };
  struct Shapes {
    PJ::Timestamp time = 0;
    std::string frame;
    std::shared_ptr<const Locations> locations;
  };
  struct Entity {
    std::shared_ptr<const ClassTable> classes;
    std::vector<Shapes> changes;
  };
  struct Camera {
    PJ::Timestamp time = 0;
    std::string frame;
    std::optional<Pinhole> pinhole;
  };
  struct Image {
    PJ::Timestamp time = 0;
    std::optional<std::array<double, 2>> size;  ///< Unknown for a compressed image.
  };
  /// A frame and the transform to it from the one where the walk began.
  using Ancestor = std::pair<std::string, Affine>;

  std::string prefix;                              ///< Of the frame ids.
  std::set<std::string> parents;                   ///< The ids that edges point to.
  std::map<std::string, std::vector<Edge>> edges;  ///< By frame id.
  std::set<std::string> named_frames;              ///< The ids that are not of entities, though they can look like it.
  std::map<std::string, Entity> entities;          ///< By path: those with shapes made of lines.

  /// The frames that `frame` is placed in at a time, itself first.
  [[nodiscard]] std::vector<Ancestor> ancestorsOf(const std::string& frame, PJ::Timestamp time) const {
    constexpr size_t kMaxFrames = 256;
    std::vector<Ancestor> out;
    Ancestor at{frame, {}};
    const auto isKnown = [&] {  // named frames can form a cycle
      return std::any_of(out.begin(), out.end(), [&](const Ancestor& known) { return known.first == at.first; });
    };
    while (out.size() < kMaxFrames && !isKnown()) {
      out.push_back(at);
      const auto it = edges.find(at.first);
      const Edge* edge = it == edges.end() ? nullptr : latestAt(it->second, time);
      if (edge != nullptr && edge->parent != nullptr) {
        if (!edge->parent_from_frame) {
          break;
        }
        at = {*edge->parent, multiply(*edge->parent_from_frame, at.second)};
        continue;
      }
      // An entity without a transform is where its parent is.
      if (named_frames.count(at.first) > 0 || !startsWith(at.first, prefix)) {
        break;
      }
      const std::string path = at.first.substr(prefix.size());
      if (!startsWith(path, "/") || !isPathSupported(path)) {
        break;
      }
      at.first = prefix + parentPath(path);
    }
    return out;
  }

  /// The shapes that the camera of `camera_entity` sees, as serialized annotations of `image_topic`.
  [[nodiscard]] std::vector<uint8_t> project(
      ChunkReader& reader, const std::vector<Camera>& cameras, const std::string& camera_entity,
      const std::string& image_topic, const Image& image) const {
    PJ::sdk::ImageAnnotations out;
    out.image_topic = image_topic;
    out.timestamp_ns = image.time;
    const Camera* camera = latestAt(cameras, image.time);
    if (camera == nullptr || !camera->pinhole) {
      return PJ::serializeImageAnnotations(out);
    }
    const Pinhole pinhole = image.size ? scaledTo(*camera->pinhole, *image.size) : *camera->pinhole;
    const auto above_camera = ancestorsOf(camera->frame, image.time);
    const auto cameraFrom = [&](const std::string& frame) -> std::optional<Affine> {
      for (const auto& [shared, shared_from_frame] : ancestorsOf(frame, image.time)) {
        const auto it = std::find_if(
            above_camera.begin(), above_camera.end(), [&id = shared](const Ancestor& a) { return a.first == id; });
        if (it != above_camera.end()) {
          return multiply(inverseRigid(it->second), shared_from_frame);
        }
      }
      return std::nullopt;
    };
    std::map<std::string, std::optional<Affine>> camera_from;  // by frame: many entities can share one
    size_t shape_bytes_left = kMaxProjectedBytes;
    size_t line_bytes_left = kMaxProjectedBytes;
    for (const auto& [path, entity] : entities) {
      constexpr size_t kFewShapes = 1024;
      if (std::min(shape_bytes_left, line_bytes_left) < kFewShapes) {
        break;
      }
      const Shapes* shapes = latestAt(entity.changes, image.time);
      if (shapes == nullptr || isWithin(path, camera_entity)) {
        continue;
      }
      auto placed = camera_from.find(shapes->frame);
      if (placed == camera_from.end()) {
        placed = camera_from.emplace(shapes->frame, cameraFrom(shapes->frame)).first;
      }
      if (!placed->second) {
        continue;
      }
      const auto located = readRows(reader, *shapes->locations, isProjected);
      if (!located) {
        return {};
      }
      const auto scene = makeSceneEntities(located->rows, *entity.classes, path, shapes->frame, shape_bytes_left);
      addProjection(scene.entities.front(), *placed->second, pinhole, line_bytes_left, out);
    }
    return PJ::serializeImageAnnotations(out);
  }
};

/// The latest value of each component of an object that several of them make up.
struct Snapshot {
  const ComponentTable& components;
  const ObjectKind& kind;
  bool is_logged = false;  ///< Whether the entity ever logs such an object.
  LatestComponents latest = {};
  std::string frame = {};  ///< Of the last object pushed.
};

/// A depth image as its cloud needs it.
struct DepthSource {
  Location at;
  ImageFormat format;
  std::optional<double> meter;
};

/// The topic of an entity that holds one kind of image. Without a name when it holds several.
struct ImageTopic {
  const ObjectKind* kind = nullptr;
  std::string name;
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
    not_shown_.clear();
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
      parents_.clear();
      named_frames_.clear();
      implicit_frames_.clear();
      static_time_ = startOf(recording);
      relations_ = Relations(recording, *index_->reader, timeline_, static_time_);
      nameImageTopics(recording);
      startHistory(recording);
      for (const auto& [path, entity] : recording.entities) {
        if (auto status = importEntity(path, entity); !status) {
          return status;
        }
        if (stopped_ || !runtimeHost().progressUpdate(++done) || runtimeHost().isStopRequested()) {
          // Not an error: the host's "Stop and Keep" flushes what was imported so far.
          report();
          return pushEntityTree(recording, path, false);
        }
      }
      if (!recording.entities.empty()) {
        if (auto status = pushEntityTree(recording, recording.entities.rbegin()->first, true); !status) {
          return status;
        }
        if (auto status = pushProjections(); !status) {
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
    for (const auto& [archetype, entities] : not_shown_) {
      const auto& [count, topic] = entities;
      runtimeHost().reportMessage(
          PJ::DataSourceMessageLevel::kWarning,
          "Rerun: " + std::string(archetype) +
              (count == 1 ? " of " + topic + " is not shown"
                          : " is not shown (" + std::to_string(count) + " entities)"));
    }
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
    Latest encoded_depth, encoded_depth_meter;
    Latest segmentation, segmentation_format;
    Latest video_codec;
    Snapshot cloud{cloudComponents(), kPointClouds};
    CloudFields cloud_fields;  ///< Those that any of its clouds has.
    Snapshot shapes{sceneComponents(), kShapes};
    Snapshot annotations{annotationComponents(), kAnnotations};
    std::shared_ptr<const ClassTable> classes;
    std::string image_topic;  ///< The one its 2D shapes lie on.
    const PinholeChange* camera = nullptr;
    std::optional<DepthSource> depth_source;  ///< Of the last depth image pushed.
    bool has_depth_cloud = false;             ///< The last cloud pushed has points.
    LatestComponents transform;
    std::string placed_frame;  ///< The one that the transform places.
    std::optional<PJ::ParserBindingHandle> video_binding;
    std::map<std::string_view, PJ::sdk::ObjectTopicHandle> object_topics;  ///< By suffix of the kind.
    std::map<std::string_view, std::string> topic_names;                   ///< Likewise.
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
    state.classes = relations_.classesOf(path);
    state.image_topic = imageTopicFor(path);
    if (const auto it = image_topics_.find(path); it != image_topics_.end() && !it->second.name.empty()) {
      state.topic_names[it->second.kind->suffix] = it->second.name;
    }
    std::set<std::string_view> archetypes;
    for (const auto& [name, info] : entity.components) {
      for (Snapshot* object : {&state.cloud, &state.shapes, &state.annotations}) {
        object->is_logged = object->is_logged || object->components.role(name) == ComponentRole::kPrimary;
      }
      archetypes.insert(std::string_view(name).substr(0, name.find(':')));
    }
    const auto isLogged = [&](const char* component) {
      const auto it = entity.components.find(component);
      return it != entity.components.end() && it->second.max_instances > 0;
    };
    state.cloud_fields = {
        .rgba = isLogged("Points3D:colors") || isLogged("Points3D:class_ids") || isLogged("Points3D:keypoint_ids"),
        .radius = isLogged("Points3D:radii"),
        .class_id = isLogged("Points3D:class_ids")};
    for (const auto archetype : kNotShown) {
      if (archetypes.count(archetype) > 0) {
        ++not_shown_.try_emplace(archetype, 0, state.topic).first->second.first;
      }
    }
    if (entity.components.count("Pinhole:parent_frame") > 0 || entity.components.count("Pinhole:child_frame") > 0) {
      warn(
          "the Pinhole of " + state.topic + " names its frames: a depth cloud is placed in that of the entity instead");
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

    const bool has_depth = entity.components.count("DepthImage:buffer") > 0;
    const auto events = relations_.eventsOf(path, has_depth ? relations_.pinholesOf(path) : nullptr);
    const auto hidden = relations_.hiddenRowsOf(path);
    const auto visit = [&](const RowView& view) {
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
        // The fields are those of the index: a file rewritten since can hold more instances.
        const int64_t planned_count =
            column->leaves.empty() ? 0 : static_cast<int64_t>(column->fields.size() / column->leaves.size());
        const int64_t count = std::min(component->count(view.row), planned_count);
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
        status = importObjects(state, view, hidden(view));
      }
      return static_cast<bool>(status);
    };
    const auto result =
        walkWithEvents(entity, *index_->reader, timeline_, static_time_, events, visit, [&](const Event& event) {
          status = event.pinhole == nullptr ? clearObjects(state, event.time)
                                            : changeCamera(state, *event.pinhole, event.time);
          return static_cast<bool>(status);
        });
    if (objectWriteHost() != nullptr) {
      if (state.image.row && !state.image_format.row) {
        warn("images of " + state.topic + " have no format: skipped");
      }
      if (state.depth.row && !state.depth_format.row) {
        warn("depth images of " + state.topic + " have no format: skipped");
      }
      if (state.segmentation.row && !state.segmentation_format.row) {
        warn("segmentation images of " + state.topic + " have no format: skipped");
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
      const uint64_t value_count = instances * info.leaf_count;
      if (info.leaves.empty() || value_count > static_cast<uint64_t>(dialog_.maxArraySize())) {
        warn(
            "component " + name + " of " + state.topic + " has " + std::to_string(value_count) +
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

  /// `hidden` rows are those that a static Clear removes. Logs and video remain: Rerun shows their history.
  PJ::Status importObjects(EntityState& state, const RowView& view, bool hidden) {
    if (objectWriteHost() == nullptr) {
      return importVideo(state, view);
    }
    if (auto status = importLog(state, view); !status || hidden) {
      return status ? importVideo(state, view) : status;
    }
    state.frame.update(view, "CoordinateFrame:frame");
    using Import = PJ::Status (RerunSource::*)(EntityState&, const RowView&);
    for (const Import import :
         {&RerunSource::importTransform, &RerunSource::importImage, &RerunSource::importSegmentation,
          &RerunSource::importDepth, &RerunSource::importEncodedDepth, &RerunSource::importSnapshots,
          &RerunSource::importVideo}) {
      if (auto status = (this->*import)(state, view); !status) {
        return status;
      }
    }
    return PJ::okStatus();
  }

  /// Applies a Clear: static values stay, the others are forgotten. Images and transforms have no empty form, so the
  /// last one stays visible.
  PJ::Status clearObjects(EntityState& state, PJ::Timestamp time) {
    if (objectWriteHost() == nullptr) {
      return PJ::okStatus();
    }
    for (Latest* latest :
         {&state.frame, &state.image, &state.image_format, &state.encoded_image, &state.depth_format,
          &state.depth_meter, &state.encoded_depth, &state.encoded_depth_meter, &state.segmentation,
          &state.segmentation_format}) {
      latest->clear();
    }
    const auto cleared_transform = std::erase_if(state.transform, [](auto& entry) { return entry.second.clear(); });
    if (history_ != nullptr && cleared_transform > 0 && state.transform.empty() && !state.placed_frame.empty()) {
      history_->edges[state.placed_frame].push_back({.time = time, .parent = nullptr, .parent_from_frame = {}});
    }
    if (state.depth.clear()) {
      state.depth_source.reset();
      if (auto status = pushDepthCloud(state, time); !status) {
        return status;
      }
    }
    for (Snapshot* object : {&state.cloud, &state.shapes, &state.annotations}) {
      const auto cleared = std::erase_if(object->latest, [](auto& entry) { return entry.second.clear(); });
      if (cleared > 0 && state.object_topics.count(object->kind.suffix) > 0) {
        if (auto status = pushSnapshot(state, *object, time); !status) {
          return status;
        }
      }
    }
    return PJ::okStatus();
  }

  PJ::Status changeCamera(EntityState& state, const PinholeChange& camera, PJ::Timestamp time) {
    state.camera = &camera;
    return objectWriteHost() == nullptr ? PJ::okStatus() : pushDepthCloud(state, time);
  }

  /// Whether an image that does not fit its format is worth a warning. A format logged ahead of the buffer it describes
  /// does not fit the previous one: that is no loss.
  static bool warnsOfMisfit(
      const EntityState& state, const Latest& buffer, const ObjectKind& kind, const RowView& view) {
    return isNew(buffer, view) || state.object_topics.count(kind.suffix) == 0;
  }

  /// The id PlotJuggler gets for the frame of an entity. Every frame id starts with the prefix: the recordings of one
  /// file must not share a transform tree.
  [[nodiscard]] std::string entityFrame(const std::string& path) const {
    return prefix_ + path;
  }

  /// The id of the frame that a component names, or of the entity at `path` when it names none.
  std::string frameId(const std::optional<std::string>& name, const std::string& path) {
    if (!name || name->empty()) {
      return entityFrame(path);
    }
    // Rerun names the implicit frame of entity /a/b "tf#/a/b"; here the entity path itself is the frame.
    constexpr std::string_view kImplicit = "tf#";
    if (startsWith(*name, kImplicit)) {
      std::string implicit = name->substr(kImplicit.size());
      if (!startsWith(implicit, "/")) {
        implicit.insert(0, "/");
      }
      if (!isPathSupported(implicit)) {
        warn("a frame name is too long or too deep: ignored");
        return entityFrame(path);
      }
      implicit_frames_.insert(implicit);
      return entityFrame(implicit);
    }
    // With a prefix, the named frame "/map" is told from the entity /map.
    return *named_frames_.insert(prefix_.empty() ? *name : prefix_ + ":" + *name).first;
  }

  /// The frame an entity's data is in: its own path unless a CoordinateFrame names another.
  std::string frameOf(const EntityState& state) {
    return frameId(readString(state.frame.column("CoordinateFrame:frame"), state.frame.index()), state.path);
  }

  /// Names the object topic of an entity: its path, with a suffix for transforms (which often accompany something else)
  /// and for a second type of object. No two topics may share a name.
  std::string uniqueTopicName(std::string name, std::string_view suffix, bool always) {
    if (always || object_topic_names_.count(name) > 0) {
      name += suffix;
    }
    while (!object_topic_names_.insert(name).second) {
      name += "_";
    }
    return name;
  }

  const std::string& topicName(EntityState& state, const ObjectKind& kind) {
    if (const auto it = state.topic_names.find(kind.suffix); it != state.topic_names.end()) {
      return it->second;
    }
    const bool is_depth_cloud = kind.suffix == kDepthClouds.suffix;
    const std::string base = is_depth_cloud ? topicName(state, kDepthImages) : state.topic;
    const bool always = is_depth_cloud || kind.type == ObjectType::kFrameTransforms;
    return state.topic_names[kind.suffix] = uniqueTopicName(base, kind.suffix, always);
  }

  /// Names the image topics of a recording ahead of its other topics: 2D shapes name the image they lie on, which can
  /// be imported after them.
  void nameImageTopics(const RecordingInfo& recording) {
    image_topics_.clear();
    cameras_.clear();
    for (const auto& [path, entity] : recording.entities) {
      std::set<const ObjectKind*> kinds;
      for (const auto& [name, info] : entity.components) {
        if (const ObjectKind* kind = imageKindOf(name)) {
          kinds.insert(kind);
        }
        if (startsWith(name, "Pinhole:")) {
          cameras_.insert(path);
        }
      }
      if (kinds.size() == 1) {
        const ObjectKind* kind = *kinds.begin();
        image_topics_[path] = {kind, uniqueTopicName(prefix_ + path, kind->suffix, false)};
      } else if (!kinds.empty()) {
        image_topics_[path] = {};
      }
    }
  }

  /// The image that the 2D shapes of an entity lie on: that of the entity or of its nearest ancestor with one, or the
  /// only one below the nearest camera. Empty when it is not clear which.
  [[nodiscard]] std::string imageTopicFor(std::string path) const {
    for (;; path = parentPath(path)) {
      if (const auto it = image_topics_.find(path); it != image_topics_.end()) {
        return it->second.name;
      }
      if (cameras_.count(path) > 0) {
        const std::string below = path == "/" ? path : path + "/";
        const ImageTopic* found = nullptr;
        for (auto it = image_topics_.lower_bound(below); it != image_topics_.end() && startsWith(it->first, below);
             ++it) {
          if (found != nullptr) {
            return {};
          }
          found = &it->second;
        }
        return found == nullptr ? std::string{} : found->name;
      }
      if (path == "/") {
        return {};
      }
    }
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
    if (kind.type == ObjectType::kSceneEntities || kind.type == ObjectType::kImageAnnotations) {
      // Each entry is complete: PlotJuggler need not read the earlier ones.
      metadata.string("pj_snapshot", "true");
    }
    auto handle = objectWriteHost()->registerTopic(topicName(state, kind), kind.type, std::move(metadata));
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

  template <typename Fetch>
  PJ::Status pushImage(EntityState& state, const SceneHistory::Image& image, Fetch&& fetch) {
    if (history_ != nullptr) {
      auto& [name, images] = images_[state.path];
      name = topicName(state, kImages);
      images.push_back(image);
    }
    return pushLater(state, kImages, image.time, std::forward<Fetch>(fetch));
  }

  PJ::Status importTransform(EntityState& state, const RowView& view) {
    if (!updateTogether(state.transform, view, isTransformComponent)) {
      return PJ::okStatus();
    }
    const ComponentRows rows = rowsOf(state.transform);
    const auto frame = [&](const char* field, const std::string& path) {
      const ComponentRow at = Archetype(rows, "Transform3D").row(field);
      return frameId(readString(at.column, at.row), path);
    };
    PJ::sdk::FrameTransform edge;
    edge.timestamp_ns = view.time;
    edge.child_frame_id = frame("child_frame", state.path);
    edge.parent_frame_id = frame("parent_frame", parentPath(state.path));
    if (edge.child_frame_id == edge.parent_frame_id) {
      return PJ::okStatus();  // on the root entity: there is nothing above it to relate to
    }
    const std::string& parent = parents_.try_emplace(edge.child_frame_id, edge.parent_frame_id).first->second;
    if (parent != edge.parent_frame_id) {
      warn("frame " + edge.child_frame_id + " changes its parent: PlotJuggler keeps the first, " + parent);
    }
    const auto transform = readTransform(rows);
    if (history_ != nullptr) {
      state.placed_frame = edge.child_frame_id;
      history_->edges[edge.child_frame_id].push_back(
          {view.time, &*history_->parents.insert(edge.parent_frame_id).first,
           transform ? std::optional(Affine{toMatrix(transform->rotation), transform->translation}) : std::nullopt});
    }
    if (!transform) {
      return PJ::okStatus();  // Rerun leaves the frame unrelated to its parent
    }
    if (transform->lost_scale) {
      warn("transforms of " + state.topic + " also scale: only their rotation and translation are used");
    }
    edge.translation = transform->translation;
    edge.rotation = transform->rotation;
    return pushNow(state, kTransforms, view.time, PJ::serializeFrameTransforms({.transforms = {edge}}));
  }

  PJ::Status importLog(EntityState& state, const RowView& view) {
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

    // The buffer and its format can come in separate rows, in either order.
    if (state.image.row && state.image_format.row && (isNew(state.image, view) || isNew(state.image_format, view))) {
      const auto pixels = readBlob(state.image.column("Image:buffer"), state.image.index());
      const auto format = readImageFormat(state.image_format.column("Image:format"), state.image_format.index());
      if (pixels && format && isImageSupported(*format, pixels->size())) {
        const std::array<double, 2> size = {static_cast<double>(format->width), static_cast<double>(format->height)};
        return pushImage(
            state, {view.time, size},
            [reader = index_->reader, at = Location::of(state.image), format = *format, time = view.time,
             frame = frameOf(state)]() -> std::vector<uint8_t> {
              const auto chunk = reader->readRow(at.ref, at.row);
              const auto bytes = chunk ? readBlob(chunk->component("Image:buffer"), at.row) : std::nullopt;
              std::vector<uint8_t> converted;
              auto image = bytes ? makeImage(format, *bytes, converted) : std::nullopt;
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
        return pushImage(
            state, {view.time, std::nullopt},
            [reader = index_->reader, at = Location::of(state.encoded_image), encoding = *encoding, time = view.time,
             frame = frameOf(state)]() -> std::vector<uint8_t> {
              const auto chunk = reader->readRow(at.ref, at.row);
              const auto blob = chunk ? readBlob(chunk->component("EncodedImage:blob"), at.row) : std::nullopt;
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

  PJ::Status importSegmentation(EntityState& state, const RowView& view) {
    static constexpr const char* kBuffer = "SegmentationImage:buffer";
    static constexpr const char* kFormat = "SegmentationImage:format";
    state.segmentation.update(view, kBuffer);
    state.segmentation_format.update(view, kFormat);
    if (!state.segmentation.row || !state.segmentation_format.row ||
        (!isNew(state.segmentation, view) && !isNew(state.segmentation_format, view))) {
      return PJ::okStatus();
    }
    const auto pixels = readBlob(state.segmentation.column(kBuffer), state.segmentation.index());
    const auto format = readImageFormat(state.segmentation_format.column(kFormat), state.segmentation_format.index());
    if (!pixels) {
      return PJ::okStatus();
    }
    if (!format || !isSegmentationSupported(*format, pixels->size())) {
      if (warnsOfMisfit(state, state.segmentation, kSegmentations, view)) {
        warn("segmentation images of " + state.topic + " have a format that is not supported: skipped");
      }
      return PJ::okStatus();
    }
    return pushLater(
        state, kSegmentations, view.time,
        [reader = index_->reader, at = Location::of(state.segmentation), format = *format, classes = state.classes,
         time = view.time, frame = frameOf(state)]() -> std::vector<uint8_t> {
          const auto chunk = reader->readRow(at.ref, at.row);
          const auto ids = chunk ? readBlob(chunk->component(kBuffer), at.row) : std::nullopt;
          std::vector<uint8_t> colored;
          auto image = ids ? makeSegmentationImage(format, *classes, *ids, colored) : std::nullopt;
          if (!image) {
            return {};
          }
          image->timestamp_ns = time;
          image->frame_id = frame;
          return PJ::serializeImage(*image);
        });
  }

  PJ::Status importDepth(EntityState& state, const RowView& view) {
    state.depth_format.update(view, "DepthImage:format");
    state.depth_meter.update(view, "DepthImage:meter");
    state.depth.update(view, "DepthImage:buffer");
    if (!state.depth.row || !state.depth_format.row ||
        (!isNew(state.depth, view) && !isNew(state.depth_format, view) && !isNew(state.depth_meter, view))) {
      return PJ::okStatus();
    }
    const auto pixels = readBlob(state.depth.column("DepthImage:buffer"), state.depth.index());
    const auto format = readImageFormat(state.depth_format.column("DepthImage:format"), state.depth_format.index());
    const auto meter = readNumber(state.depth_meter.column("DepthImage:meter"), state.depth_meter.index());
    const bool is_empty = !pixels || pixels->empty();
    if (is_empty || !format) {
      state.depth_source.reset();
      if (auto status = pushDepthCloud(state, view.time); !status || is_empty) {
        return status;
      }
    }
    if (!format || !isDepthSupported(*format, pixels->size())) {
      if (warnsOfMisfit(state, state.depth, kDepthImages, view)) {
        warn("depth images of " + state.topic + " have a format that is not supported: skipped");
      }
      return PJ::okStatus();
    }
    state.depth_source = DepthSource{Location::of(state.depth), *format, meter};
    if (auto status = pushDepthCloud(state, view.time); !status) {
      return status;
    }
    return pushLater(
        state, kDepthImages, view.time,
        [reader = index_->reader, at = Location::of(state.depth), format = *format, meter, time = view.time,
         frame = frameOf(state)]() -> std::vector<uint8_t> {
          const auto chunk = reader->readRow(at.ref, at.row);
          const auto bytes = chunk ? readBlob(chunk->component("DepthImage:buffer"), at.row) : std::nullopt;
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

  /// Pushes the current depth image as the points that the camera sees, if it has a camera; without one, or without a
  /// depth image, nothing takes the place of the cloud before.
  PJ::Status pushDepthCloud(EntityState& state, PJ::Timestamp time) {
    const bool visible = state.depth_source && state.camera != nullptr && state.camera->pinhole;
    if (!visible && !state.has_depth_cloud) {
      return PJ::okStatus();
    }
    state.has_depth_cloud = visible;
    const std::string frame =
        state.camera == nullptr ? frameOf(state) : frameId(state.camera->frame, state.camera->entity);
    if (!visible) {
      return pushLater(state, kDepthClouds, time, [frame] {
        std::vector<uint8_t> storage;
        return serializeCloud(makePointCloud({}, {}, storage), frame);
      });
    }
    return pushLater(
        state, kDepthClouds, time,
        [reader = index_->reader, depth = *state.depth_source, pinhole = *state.camera->pinhole,
         frame]() -> std::vector<uint8_t> {
          const auto chunk = reader->readRow(depth.at.ref, depth.at.row);
          const auto pixels = chunk ? readBlob(chunk->component("DepthImage:buffer"), depth.at.row) : std::nullopt;
          std::vector<uint8_t> storage;
          return serializeCloud(
              pixels ? makeDepthCloud(depth.format, depth.meter, *pixels, pinhole, storage) : std::nullopt, frame);
        });
  }

  PJ::Status importEncodedDepth(EntityState& state, const RowView& view) {
    static constexpr const char* kBlob = "EncodedDepthImage:blob";
    static constexpr const char* kMeter = "EncodedDepthImage:meter";
    state.encoded_depth.update(view, kBlob);
    state.encoded_depth_meter.update(view, kMeter);
    if (!state.encoded_depth.row || (!isNew(state.encoded_depth, view) && !isNew(state.encoded_depth_meter, view))) {
      return PJ::okStatus();
    }
    const auto bytes = readBlob(state.encoded_depth.column(kBlob), state.encoded_depth.index());
    const auto meter = readNumber(state.encoded_depth_meter.column(kMeter), state.encoded_depth_meter.index());
    if (!bytes) {
      return PJ::okStatus();
    }
    if (!makeEncodedDepthImage(meter, *bytes)) {
      if (warnsOfMisfit(state, state.encoded_depth, kDepthImages, view)) {
        warn("EncodedDepthImage of " + state.topic + " is not shown: it is not a 16-bit PNG in millimeters");
      }
      return PJ::okStatus();
    }
    return pushLater(
        state, kDepthImages, view.time,
        [reader = index_->reader, at = Location::of(state.encoded_depth), meter, time = view.time,
         frame = frameOf(state)]() -> std::vector<uint8_t> {
          const auto chunk = reader->readRow(at.ref, at.row);
          const auto blob = chunk ? readBlob(chunk->component(kBlob), at.row) : std::nullopt;
          auto depth = blob ? makeEncodedDepthImage(meter, *blob) : std::nullopt;
          if (!depth) {
            return {};
          }
          depth->timestamp_ns = time;
          depth->frame_id = frame;
          return PJ::serializeImage(*depth);
        });
  }

  PJ::Status importSnapshots(EntityState& state, const RowView& view) {
    for (Snapshot* object : {&state.cloud, &state.shapes, &state.annotations}) {
      if (object->is_logged && update(state, *object, view)) {
        const auto blob = object->latest.find("Asset3D:blob");
        if (blob != object->latest.end() && isNew(blob->second, view) && hasUnsupportedAsset(rowsOf(object->latest))) {
          warn("the asset of " + state.topic + " is not shown: PlotJuggler loads glTF, GLB, STL and OBJ");
        }
        if (auto status = pushSnapshot(state, *object, view.time); !status) {
          return status;
        }
      }
    }
    return PJ::okStatus();
  }

  /// Takes the components of a row into `object`. Returns whether there is now another object to push.
  bool update(const EntityState& state, Snapshot& object, const RowView& view) {
    auto& latest = object.latest;
    const auto roleOf = [&](const auto& entry) { return object.components.role(entry.first); };
    (void)updateTogether(latest, view, [&](std::string_view component) {
      return object.components.role(component) == ComponentRole::kPose;
    });
    for (const auto& component : view.chunk->components) {
      const ComponentRole role = object.components.role(component.name);
      if (role == ComponentRole::kNone || component.data->IsNull(view.row)) {
        continue;
      }
      if (!object.components.isReadable(component)) {
        warn("component " + component.name + " of " + state.topic + " has an unexpected type: ignored");
        continue;
      }
      if (role != ComponentRole::kPose) {
        latest[component.name].update(view, component.name);
      }
    }
    if (std::none_of(latest.begin(), latest.end(), [&](const auto& entry) {
          return roleOf(entry) == ComponentRole::kPrimary;
        })) {
      return false;
    }
    return std::any_of(latest.begin(), latest.end(), [&](const auto& entry) { return isNew(entry.second, view); }) ||
           (isNew(state.frame, view) && frameOf(state) != object.frame);
  }

  /// Pushes the complete object that `object` describes.
  PJ::Status pushSnapshot(EntityState& state, Snapshot& object, PJ::Timestamp time) {
    object.frame = frameOf(state);
    auto located = std::make_shared<Locations>();
    for (const auto& [component, latest] : object.latest) {
      located->emplace_back(component, Location::of(latest));
    }
    const std::shared_ptr<const Locations> locations = std::move(located);
    if (history_ != nullptr && object.kind.type == ObjectType::kSceneEntities && line_entities_.count(state.path) > 0) {
      auto& entity = history_->entities[state.path];
      entity.classes = state.classes;
      entity.changes.push_back({time, object.frame, locations});
    }
    return pushLater(
        state, object.kind, time,
        [reader = index_->reader, locations, type = object.kind.type, classes = state.classes, id = state.path,
         frame = object.frame, image_topic = state.image_topic, fields = state.cloud_fields,
         time]() -> std::vector<uint8_t> {
          const auto read = readRows(*reader, *locations, [](const std::string&) { return true; });
          if (!read) {
            return {};
          }
          const ComponentRows& rows = read->rows;
          if (type == ObjectType::kImageAnnotations) {
            return PJ::serializeImageAnnotations(makeImageAnnotations(rows, *classes, image_topic, time));
          }
          if (type == ObjectType::kSceneEntities) {
            size_t bytes_left = kMaxSceneBytes;
            return PJ::serializeSceneEntities(makeSceneEntities(rows, *classes, id, frame, bytes_left));
          }
          std::vector<uint8_t> storage;
          return serializeCloud(makePointCloud(rows, *classes, storage, fields), frame);
        });
  }

  static std::vector<uint8_t> serializeCloud(std::optional<PJ::sdk::PointCloud> cloud, const std::string& frame) {
    if (!cloud) {
      return {};
    }
    // Unstamped: PlotJuggler places a stamped cloud where its frame was at the stamp, Rerun where it is at the cursor.
    cloud->timestamp_ns = 0;
    cloud->frame_id = frame;
    return PJ::serializePointCloud(*cloud);
  }

  PJ::Status importVideo(EntityState& state, const RowView& view) {
    state.video_codec.update(view, "VideoStream:codec");
    if (!readBlob(view.chunk->component("VideoStream:sample"), view.row)) {
      return PJ::okStatus();
    }
    const std::string format =
        videoFormat(readNumber(state.video_codec.column("VideoStream:codec"), state.video_codec.index()));
    if (format.empty()) {
      warn("the video codec of " + state.topic + " is not supported: skipped");
      return PJ::okStatus();
    }
    if (!state.video_binding) {
      auto binding = runtimeHost().ensureParserBinding(
          {.topic_name = topicName(state, kVideos),
           .parser_encoding = "protobuf",
           .type_name = PJ::kSchemaVideoFrame,
           .schema = {},
           .parser_config_json = {}});
      if (!binding) {
        // A host without the protobuf parser still gets everything else.
        warn("video of " + state.topic + " needs the Protobuf parser extension: " + binding.error());
        return PJ::okStatus();
      }
      state.video_binding = *binding;
    }
    return runtimeHost().pushMessage(
        *state.video_binding, view.time,
        [reader = index_->reader, at = Location{view.ref, view.row}, format, time = view.time,
         frame = frameOf(state)]() -> std::vector<uint8_t> {
          const auto chunk = reader->readRow(at.ref, at.row);
          const auto sample = chunk ? readBlob(chunk->component("VideoStream:sample"), at.row) : std::nullopt;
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

  /// Rerun relates every entity to its parent; PlotJuggler only knows the transforms it is given. Links with an
  /// identity each entity that logs none, so that a cloud at /robot/lidar/points is found from /. Entities after
  /// `last_imported` are left out: whether they log a transform is not known yet. `complete` is whether all of the
  /// recording was read.
  PJ::Status pushEntityTree(const RecordingInfo& recording, const std::string& last_imported, bool complete) {
    if (objectWriteHost() == nullptr) {
      return PJ::okStatus();
    }
    std::set<std::string> to_link;
    std::copy_if(
        implicit_frames_.begin(), implicit_frames_.end(), std::inserter(to_link, to_link.end()),
        [&](const std::string& path) { return complete || path <= last_imported; });
    for (const auto& [entity_path, entity] : recording.entities) {
      if (entity_path > last_imported) {
        break;
      }
      const bool spatial = std::any_of(entity.components.begin(), entity.components.end(), [](const auto& component) {
        return startsWith(component.first, "Points3D:") || startsWith(component.first, "Transform3D:") ||
               startsWith(component.first, "DepthImage:") || startsWith(component.first, "Pinhole:") ||
               sceneComponents().role(component.first) == ComponentRole::kPrimary;
      });
      if (spatial) {
        to_link.insert(entity_path);
      }
    }
    PJ::sdk::FrameTransforms tree;
    std::set<std::string> linked = {entityFrame("/")};
    const auto link = [&](const std::string& child, const std::string& parent) {
      if (parents_.count(child) == 0) {
        PJ::sdk::FrameTransform edge;
        edge.timestamp_ns = static_time_;
        edge.parent_frame_id = parent;
        edge.child_frame_id = child;
        tree.transforms.push_back(std::move(edge));
      }
    };
    for (std::string path : to_link) {
      for (; linked.insert(entityFrame(path)).second; path = parentPath(path)) {
        link(entityFrame(path), entityFrame(parentPath(path)));
      }
    }
    // Rerun leaves a named frame that no transform places unrelated to the entities, and shows it only in a view set
    // to it. PlotJuggler views start at the root, so such a frame is put there. Not after a stop: an entity that was
    // not read may place it.
    for (const std::string& frame : named_frames_) {
      if (complete && linked.insert(frame).second) {
        link(frame, entityFrame("/"));
      }
    }
    if (tree.empty()) {
      return PJ::okStatus();
    }
    auto topic = objectWriteHost()->registerTopic(
        uniqueTopicName(entityFrame("/_entity_tree"), kTransforms.suffix, false), ObjectType::kFrameTransforms);
    if (!topic) {
      return PJ::unexpected(topic.error());
    }
    const auto payload = PJ::serializeFrameTransforms(tree);
    return objectWriteHost()->pushOwned(*topic, static_time_, PJ::Span<const uint8_t>(payload.data(), payload.size()));
  }

  /// Whether the camera of the images of an entity can see a 3D shape.
  [[nodiscard]] bool seesShapes(const std::string& image_path) const {
    const auto* pinholes = relations_.pinholesOf(image_path);
    return pinholes != nullptr &&
           std::any_of(
               pinholes->begin(), pinholes->end(), [](const auto& c) { return c.pinhole && c.pinhole->resolution; }) &&
           std::any_of(line_entities_.begin(), line_entities_.end(), [&](const std::string& path) {
             return !isWithin(path, pinholes->front().entity);
           });
  }

  /// Starts a history if the recording needs one: it holds every transform in memory, which a long one has millions of.
  void startHistory(const RecordingInfo& recording) {
    images_.clear();
    line_entities_.clear();
    history_.reset();
    for (const auto& [path, entity] : recording.entities) {
      if (std::any_of(entity.components.begin(), entity.components.end(), [](const auto& component) {
            const auto& [name, info] = component;
            return info.max_instances > 0 && isProjected(name) &&
                   sceneComponents().role(name) == ComponentRole::kPrimary;
          })) {
        line_entities_.insert(path);
      }
    }
    if (std::any_of(image_topics_.begin(), image_topics_.end(), [&](const auto& image) {
          const ObjectKind* kind = image.second.kind;  // null when there are several
          return (kind == nullptr || kind == &kImages) && seesShapes(image.first);
        })) {
      history_ = std::make_shared<SceneHistory>();
      history_->prefix = prefix_;
    }
  }

  /// Gives each image seen by a camera a topic with the 3D shapes that the camera sees.
  PJ::Status pushProjections() {
    if (history_ == nullptr || history_->entities.empty()) {
      return PJ::okStatus();
    }
    // Several entities can place the same frame.
    for (auto& [frame, edges] : history_->edges) {
      std::stable_sort(edges.begin(), edges.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    }
    std::map<std::string, std::vector<SceneHistory::Camera>> cameras_of;  // by entity path of the image
    for (const auto& [path, images] : images_) {
      if (seesShapes(path)) {
        for (const auto& change : *relations_.pinholesOf(path)) {
          cameras_of[path].push_back({change.time, frameId(change.frame, change.entity), change.pinhole});
        }
      }
    }
    // Complete only now. From the first push on the history is read, by other threads too.
    history_->named_frames = named_frames_;
    for (auto& [path, changes] : cameras_of) {
      const auto cameras = std::make_shared<const std::vector<SceneHistory::Camera>>(std::move(changes));
      const std::string& camera_entity = relations_.pinholesOf(path)->front().entity;
      const auto& [image_topic, images] = images_.at(path);
      EntityState state;
      state.topic_names[kProjections.suffix] = uniqueTopicName(image_topic, kProjections.suffix, true);
      for (const SceneHistory::Image& image : images) {
        auto status = pushLater(
            state, kProjections, image.time,
            [reader = index_->reader, history = std::shared_ptr<const SceneHistory>(history_), cameras,
             entity = camera_entity, topic = image_topic,
             image] { return history->project(*reader, *cameras, entity, topic, image); });
        if (!status) {
          return status;
        }
      }
    }
    return PJ::okStatus();
  }

  RerunDialog dialog_;
  std::shared_ptr<const RecordingIndex> index_;
  TimelineInfo timeline_;
  PJ::Timestamp static_time_ = 0;
  std::string prefix_;
  std::map<std::string, std::string> parents_;  ///< The first parent of each frame that a transform places, by id.
  std::set<std::string> named_frames_;     ///< Of the current recording: the ids of the frames that components name.
  std::set<std::string> implicit_frames_;  ///< The entity paths that components name as frames.
  Relations relations_;                    ///< Of the current recording, as the two below.
  std::map<std::string, ImageTopic> image_topics_;  ///< By entity path.
  std::set<std::string> cameras_;                   ///< The entities with a Pinhole.
  std::set<std::string> line_entities_;             ///< Those that log 3D shapes made of lines.
  std::shared_ptr<SceneHistory> history_;           ///< Null when no camera can see a shape.
  /// By entity path, while there is a history: the name of its topic of kImages and the entries.
  std::map<std::string, std::pair<std::string, std::vector<SceneHistory::Image>>> images_;
  std::set<std::string> object_topic_names_;
  std::map<std::string, uint64_t> warnings_;
  std::map<std::string_view, std::pair<uint64_t, std::string>> not_shown_;  ///< Per archetype: entities, first topic.
  bool stopped_ = false;
};

}  // namespace

PJ_DATA_SOURCE_PLUGIN(RerunSource, kRerunManifest)

PJ_DIALOG_PLUGIN(RerunDialog, kRerunManifest)
