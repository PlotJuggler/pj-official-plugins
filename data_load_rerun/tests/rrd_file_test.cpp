// SPDX-License-Identifier: MIT
#include "rrd_file.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <numeric>
#include <pj_base/builtin/image_annotations_codec.hpp>
#include <pj_base/builtin/point_cloud_codec.hpp>
#include <pj_base/builtin/scene_entities_codec.hpp>
#include <random>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "annotation_convert.hpp"
#include "cloud_convert.hpp"
#include "object_convert.hpp"
#include "recording_index.hpp"
#include "relations.hpp"
#include "scene_convert.hpp"

namespace pj_rerun {
namespace {

std::string readAll(const std::string& name) {
  std::ifstream in(std::string(RERUN_TEST_DATA_DIR) + "/" + name, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

/// A file with the given content, removed at the end of the test.
class TempFile {
 public:
  explicit TempFile(const std::string& content) {
    path_ = std::filesystem::temp_directory_path() /
            ("rrd_file_test_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + ".rrd");
    std::ofstream(path_, std::ios::binary) << content;
  }
  ~TempFile() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  [[nodiscard]] std::string path() const {
    return path_.string();
  }

 private:
  std::filesystem::path path_;
};

PJ::Span<const uint8_t> bytesOf(const std::string& text) {
  return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

/// `value` as 8 little-endian bytes, or fewer.
std::string littleEndian(uint64_t value, size_t size = 8) {
  std::string out;
  for (size_t i = 0; i < size; ++i) {
    out += static_cast<char>(value >> (8 * i));
  }
  return out;
}

std::string message(uint64_t kind, const std::string& payload) {
  return littleEndian(kind) + littleEndian(payload.size()) + payload;
}

const std::string& streamHeader() {
  static const std::string header = readAll("scene_0.47.0.rrd").substr(0, 12);
  return header;
}

/// A length-delimited protobuf field.
std::string field(int number, const std::string& payload) {
  std::string out(1, static_cast<char>(number * 8 + 2));
  size_t size = payload.size();
  for (; size >= 0x80; size >>= 7U) {
    out += static_cast<char>((size & 0x7FU) | 0x80U);
  }
  return out + static_cast<char>(size) + payload;
}

/// What comes before the Arrow payload in an ArrowMsg: the store, and an uncompressed Arrow IPC encoding.
std::string envelope(const std::string& recording_id) {
  return field(1, std::string("\x08\x01", 2) + field(2, recording_id)) + std::string("\x20\x01", 2);
}

/// Runs every conversion the import and the lazy fetches do on a row; returns how many gave a result.
size_t convertRow(const RowView& view) {
  const Chunk& chunk = *view.chunk;
  size_t converted = 0;
  std::vector<uint8_t> storage;
  for (const auto& component : chunk.components) {
    const LeafReader reader(component.data->values());
    const int64_t count = component.count(view.row);
    for (int64_t i = 0; i < count; ++i) {
      for (size_t leaf = 0; leaf < reader.leafCount(); ++leaf) {
        const auto value = reader.value(leaf, component.data->value_offset(view.row) + i);
        converted += PJ::sdk::isNull(value) ? 0 : 1;
      }
    }
    converted += readString(&component, view.row) ? 1 : 0;
    converted += readNumber(&component, view.row) ? 1 : 0;
    if (const auto blob = readBlob(&component, view.row)) {
      converted += std::accumulate(blob->begin(), blob->end(), size_t{0}) > 0 ? 1 : 0;
      converted += sniffImageEncoding(*blob) ? 1 : 0;
    }
  }
  const auto pixels = readBlob(chunk.component("Image:buffer"), view.row);
  const auto format = readImageFormat(chunk.component("Image:format"), view.row);
  if (pixels && format) {
    converted += makeImage(*format, *pixels, storage) ? 1 : 0;
  }
  const auto depth = readBlob(chunk.component("DepthImage:buffer"), view.row);
  const auto depth_format = readImageFormat(chunk.component("DepthImage:format"), view.row);
  if (depth && depth_format) {
    const auto meter = readNumber(chunk.component("DepthImage:meter"), view.row);
    converted += makeDepthImage(*depth_format, meter, *depth, storage) ? 1 : 0;
  }
  ComponentRows rows;
  for (const auto& component : chunk.components) {
    rows[component.name] = {&component, view.row};
  }
  converted += readTransform(rows) ? 1 : 0;
  const auto classes = readAnnotationContext(chunk.component("AnnotationContext:context"), view.row);
  size_t bytes_left = kMaxSceneBytes;
  const auto shapes = makeSceneEntities(rows, classes, "id", "frame", bytes_left);
  const auto annotations = makeImageAnnotations(rows, classes, "image", view.time);
  converted += classes.size() + (PJ::serializeSceneEntities(shapes).empty() ? 0 : 1) +
               (PJ::serializeImageAnnotations(annotations).empty() ? 0 : 1);
  if (const auto cloud = makePointCloud(rows, classes, storage)) {
    converted += PJ::serializePointCloud(*cloud).empty() ? 0 : 1;
  }
  const auto pinhole = readPinhole(rows);
  converted += pinhole ? 1 : 0;
  if (depth && depth_format) {
    // Cameras are logged on other entities.
    const Pinhole camera = pinhole.value_or(Pinhole{.focal_length = {100, 110}, .principal_point = {3, 2}});
    converted += makeDepthCloud(*depth_format, std::nullopt, *depth, camera, storage) ? 1 : 0;
  }
  const auto ids = readBlob(chunk.component("SegmentationImage:buffer"), view.row);
  const auto ids_format = readImageFormat(chunk.component("SegmentationImage:format"), view.row);
  if (ids && ids_format) {
    converted += makeSegmentationImage(*ids_format, classes, *ids, storage) ? 1 : 0;
  }
  if (const auto png = readBlob(chunk.component("EncodedDepthImage:blob"), view.row)) {
    converted += makeEncodedDepthImage(std::nullopt, *png) ? 1 : 0;
  }
  return converted;
}

TEST(RrdFileTest, IntactFileHasNoDamage) {
  for (const char* name : {"scene_0.23.4.rrd", "scene_0.28.2.rrd", "scene_0.47.0.rrd"}) {
    const auto file = RrdFile::open(std::string(RERUN_TEST_DATA_DIR) + "/" + name);
    ASSERT_TRUE(file) << name << ": " << file.error();
    EXPECT_EQ((*file)->damage(), "") << name;
    EXPECT_FALSE((*file)->chunks().empty()) << name;
  }
}

// What a lazy fetch finds when the file was written again.
TEST(RrdFileTest, RowsAreCheckedWhenAChunkIsReadAgain) {
  const auto file = RrdFile::open(std::string(RERUN_TEST_DATA_DIR) + "/scene_0.47.0.rrd");
  ASSERT_TRUE(file) << file.error();
  ChunkReader reader(*file);
  ChunkRef ref = (*file)->chunks().at(0).ref;
  const auto chunk = reader.read(ref);
  ASSERT_TRUE(chunk) << chunk.error();
  EXPECT_NE(reader.readRow(ref, (*chunk)->rows - 1), nullptr);
  EXPECT_EQ(reader.readRow(ref, (*chunk)->rows), nullptr);
  ref.offset += 1;
  EXPECT_EQ(reader.readRow(ref, 0), nullptr);
}

TEST(RrdFileTest, ImplausibleSizesAreRefused) {
  const auto file = RrdFile::open(std::string(RERUN_TEST_DATA_DIR) + "/scene_0.47.0.rrd");
  ASSERT_TRUE(file) << file.error();
  ChunkRef ref = (*file)->chunks().at(0).ref;
  ref.uncompressed_size = (uint64_t{2} << 30U) + 1;
  const auto batch = (*file)->readBatch(ref);
  ASSERT_FALSE(batch);
  EXPECT_NE(batch.error().find("implausible"), std::string::npos) << batch.error();
}

TEST(LeafSpecsTest, NestedListsAreCountedBeforeTheyAreListed) {
  const auto nested = [](std::shared_ptr<arrow::DataType> type, int depth) {
    for (int i = 0; i < depth; ++i) {
      type = arrow::fixed_size_list(type, 64);
    }
    return type;
  };
  EXPECT_EQ(leafSpecs(*nested(arrow::float32(), 2), "").size(), 4096U);
  EXPECT_EQ(countLeaves(*nested(arrow::float32(), 5)), 1U << 30U);
  EXPECT_EQ(countLeaves(*nested(arrow::float32(), 20)), uint64_t{1} << 32U);
  EXPECT_TRUE(leafSpecs(*nested(arrow::float32(), 20), "").empty());
  // Nothing to plot in it, however often it repeats.
  EXPECT_TRUE(leafSpecs(*nested(arrow::list(arrow::float32()), 20), "").empty());
  const auto empty = arrow::MakeEmptyArray(nested(arrow::float32(), 5));
  ASSERT_TRUE(empty.ok());
  EXPECT_EQ(LeafReader(*empty).leafCount(), 0U);
}

TEST(RrdFileTest, RejectsOtherFiles) {
  const auto errorOf = [](const std::string& content) {
    const TempFile file(content);
    const auto opened = RrdFile::open(file.path());
    return opened ? std::string("opened") : opened.error();
  };
  EXPECT_NE(errorOf("").find("empty"), std::string::npos);
  EXPECT_NE(errorOf("PAR1 is something else").find("not a Rerun"), std::string::npos);
  EXPECT_NE(errorOf("RRF1" + std::string(20, '\0')).find("older than 0.23"), std::string::npos);
  EXPECT_NE(errorOf(std::string("RRF2\0\x16\0\0\1\2\0\0", 12)).find("0.22"), std::string::npos);
  EXPECT_FALSE(RrdFile::open("/nonexistent/file.rrd"));
}

// A recording still being written, or whose program crashed, ends anywhere.
TEST(RrdFileTest, TruncatedFileKeepsTheCompleteChunks) {
  const std::string content = readAll("scene_0.47.0.rrd");
  const TempFile file(content.substr(0, content.size() / 2));
  const auto index = buildIndex(file.path());
  ASSERT_TRUE(index) << index.error();
  ASSERT_EQ((*index)->problems.size(), 1U);
  EXPECT_NE((*index)->problems[0].find("truncated"), std::string::npos);
  ASSERT_EQ((*index)->recordings.size(), 1U);
  EXPECT_FALSE((*index)->recordings[0].entities.empty());
}

TEST(RrdFileTest, ConcatenatedFilesAreAllRead) {
  const TempFile file(readAll("scene_0.47.0.rrd") + readAll("second_0.47.0.rrd") + readAll("scene_0.23.4.rrd"));
  const auto index = buildIndex(file.path());
  ASSERT_TRUE(index) << index.error();
  EXPECT_TRUE((*index)->problems.empty());
  ASSERT_EQ((*index)->recordings.size(), 2U);
  EXPECT_EQ((*index)->recordings[0].id, "scene");
  EXPECT_EQ((*index)->recordings[1].id, "second");
}

TEST(RrdFileTest, EnvelopeIsParsedWithoutThePayload) {
  const std::string start = envelope("abc") + field(5, std::string(5000, 'x'));
  const size_t payload_at = start.size() - 5000;
  const auto parsed = parseArrowMsg(bytesOf(start.substr(0, payload_at)), start.size(), 100);
  ASSERT_TRUE(parsed) << parsed.error();
  EXPECT_EQ(parsed->store.recording_id, "abc");
  EXPECT_EQ(parsed->ref.offset, 100 + payload_at);
  EXPECT_EQ(parsed->ref.size, 5000U);
  // The length of the payload is cut, or there is no payload, or it does not fit the message.
  EXPECT_FALSE(parseArrowMsg(bytesOf(start.substr(0, payload_at - 1)), start.size(), 0));
  EXPECT_FALSE(parseArrowMsg(bytesOf(envelope("abc")), start.size(), 0));
  EXPECT_FALSE(parseArrowMsg(bytesOf(start.substr(0, payload_at)), start.size() - 1, 0));
}

// The scan reads the start of a message first: here that ends inside the recording id.
TEST(RrdFileTest, LongEnvelopeIsReadWhole) {
  const std::string id(3000, 'r');
  const TempFile file(streamHeader() + message(2, envelope(id) + field(5, std::string(2000, 'x'))));
  const auto opened = RrdFile::open(file.path());
  ASSERT_TRUE(opened) << opened.error();
  EXPECT_EQ((*opened)->damage(), "");
  ASSERT_EQ((*opened)->chunks().size(), 1U);
  EXPECT_EQ((*opened)->chunks()[0].store.recording_id, id);
  EXPECT_EQ((*opened)->chunks()[0].ref.size, 2000U);
}

TEST(RrdFileTest, MessagesOfUnknownKindsAreSkipped) {
  const std::string scene = readAll("scene_0.47.0.rrd");
  const auto chunksOf = [](const std::string& content, std::string& damage) {
    const TempFile file(content);
    const auto opened = RrdFile::open(file.path());
    damage = opened ? (*opened)->damage() : opened.error();
    return opened ? (*opened)->chunks().size() : 0;
  };
  std::string damage;
  const size_t intact = chunksOf(scene, damage);
  ASSERT_GT(intact, 0U);
  EXPECT_EQ(chunksOf(streamHeader() + message(9, "future") + scene.substr(12), damage), intact);
  EXPECT_EQ(damage, "");
  // Longer than the file: not a message.
  EXPECT_EQ(chunksOf(streamHeader() + littleEndian(9) + littleEndian(1U << 30U) + scene.substr(12), damage), 0U);
  EXPECT_NE(damage.find("unrecognized data after byte 12"), std::string::npos) << damage;
}

TEST(RrdFileTest, FooterHasAnyNumberOfEntries) {
  const std::string scene = readAll("scene_0.47.0.rrd");
  const std::string body = scene.substr(0, scene.size() - 32);
  const auto damageWith = [&](size_t entries, uint64_t count) {
    // Another stream follows: it is found only when the footer is measured right.
    const TempFile file(
        body + std::string(entries * 20, '\x07') + "RRF2FOOT" + littleEndian(count, 4) + readAll("second_0.47.0.rrd"));
    const auto index = buildIndex(file.path());
    if (!index) {
      return index.error();
    }
    EXPECT_EQ((*index)->recordings.size(), (*index)->problems.empty() ? 2U : 1U);
    return (*index)->problems.empty() ? std::string() : (*index)->problems[0];
  };
  for (const size_t entries : {0U, 1U, 2U, 200U}) {
    EXPECT_EQ(damageWith(entries, entries), "") << entries;
  }
  EXPECT_NE(damageWith(2, 1).find("unrecognized data"), std::string::npos);
}

// Six recordings of the same times, from three writers and not in the order they were logged.
TEST(WalkEntityTest, OverlappingChunksAreOrderedWithinAndOverTheBudget) {
  std::string content;
  for (int i = 0; i < 2; ++i) {
    content += readAll("scene_0.47.0.rrd") + readAll("scene_0.28.2.rrd") + readAll("scene_0.23.4.rrd");
  }
  const TempFile file(content);
  const auto index = buildIndex(file.path());
  ASSERT_TRUE(index) << index.error();
  ASSERT_EQ((*index)->recordings.size(), 1U);
  const EntityInfo& entity = (*index)->recordings[0].entities.at("/robot/speed");
  ASSERT_GE(entity.chunks.size(), 6U);

  uint64_t rows = 0;
  for (const auto& chunk : entity.chunks) {
    rows += chunk.rows;
  }

  using Order = std::vector<std::tuple<PJ::Timestamp, RowId, double>>;
  const auto walk = [&](uint64_t budget, int64_t& most_alive) {
    Order order;
    std::vector<std::weak_ptr<const Chunk>> seen;
    const auto visit = [&](const RowView& view) {
      const auto row = static_cast<size_t>(view.row);
      EXPECT_EQ(view.time, view.chunk->timeline("stamp")->values[row]);
      const auto value = readNumber(view.chunk->component("Scalars:scalars"), view.row);
      order.emplace_back(view.time, view.chunk->row_ids[row], value.value_or(-1));
      if (std::none_of(seen.begin(), seen.end(), [&](const auto& c) { return c.lock() == view.chunk; })) {
        seen.push_back(view.chunk);
      }
      most_alive = std::max<int64_t>(
          most_alive, std::count_if(seen.begin(), seen.end(), [](const auto& c) { return !c.expired(); }));
      return true;
    };
    const auto result = walkEntity(entity, *(*index)->reader, *(*index)->timeline("stamp"), 0, visit, budget);
    EXPECT_EQ(result.unreadable_chunks, 0U);
    return order;
  };
  int64_t alive_over_budget = 0;
  int64_t alive_held = 0;
  const Order over_budget = walk(0, alive_over_budget);
  const Order held = walk(kOverlapBudget, alive_held);
  EXPECT_EQ(held.size(), rows);
  EXPECT_TRUE(std::is_sorted(held.begin(), held.end()));
  EXPECT_EQ(over_budget, held);
  EXPECT_LE(alive_over_budget, 5);
  EXPECT_GT(alive_held, 5);
}

// Whatever the bytes, reading ends with an error or partial data.
TEST(RrdFileTest, CorruptedFilesDoNotCrash) {
  std::mt19937 random(1);
  size_t temporal_rows = 0;
  size_t converted = 0;
  for (const char* name : {"scene_0.23.4.rrd", "scene_0.47.0.rrd", "shapes_0.47.0.rrd", "overlays_0.47.0.rrd"}) {
    const std::string intact = readAll(name);
    for (int round = 0; round < 60; ++round) {
      std::string content = intact;
      for (int i = 0; i < 20; ++i) {
        content[random() % content.size()] = static_cast<char>(random());
      }
      const TempFile file(content);
      const auto index = buildIndex(file.path());
      if (!index) {
        continue;
      }
      const TimelineInfo timeline = (*index)->timelines.empty() ? TimelineInfo{} : (*index)->timelines[0];
      for (const auto& recording : (*index)->recordings) {
        const Relations relations(recording, *(*index)->reader, timeline, 0);
        for (const auto& [path, entity] : recording.entities) {
          converted += relations.eventsOf(path, relations.pinholesOf(path)).size();
          (void)walkEntity(entity, *(*index)->reader, timeline, 0, [&](const RowView& view) {
            temporal_rows += view.is_static ? 0 : 1;
            converted += convertRow(view);
            return true;
          });
        }
      }
    }
  }
  EXPECT_GT(temporal_rows, 0U);
  EXPECT_GT(converted, 0U);
}

}  // namespace
}  // namespace pj_rerun
