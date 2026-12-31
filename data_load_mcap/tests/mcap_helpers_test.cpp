#define MCAP_IMPLEMENTATION
#include "../mcap_helpers.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mcap/writer.hpp>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

using namespace PJ::McapHelpers;

// In-memory MCAP writer/reader: no disk I/O, so the tests are fast and portable.
class MemoryWritable : public mcap::IWritable {
 public:
  void handleWrite(const std::byte* data, uint64_t size) override {
    const auto* bytes = reinterpret_cast<const uint8_t*>(data);
    buffer_.insert(buffer_.end(), bytes, bytes + size);
  }

  void end() override {}

  uint64_t size() const override {
    return buffer_.size();
  }

  const std::vector<uint8_t>& data() const {
    return buffer_;
  }

 private:
  std::vector<uint8_t> buffer_;
};

class MemoryReadable : public mcap::IReadable {
 public:
  explicit MemoryReadable(const std::vector<uint8_t>& data) : data_(data) {}

  uint64_t size() const override {
    return data_.size();
  }

  uint64_t read(std::byte** output, uint64_t offset, uint64_t size) override {
    if (offset >= data_.size()) {
      *output = nullptr;
      return 0;
    }
    uint64_t available = std::min(size, data_.size() - offset);
    read_buffer_.resize(available);
    std::memcpy(read_buffer_.data(), data_.data() + offset, available);
    *output = read_buffer_.data();
    return available;
  }

 private:
  const std::vector<uint8_t>& data_;
  std::vector<std::byte> read_buffer_;
};

// A minimal valid MCAP file with one schema, one channel, messages and a summary. Chunked by default; chunked=false
// gives a flat recording, with_message_index=false suppresses Message Index records (a valid, spec-conformant writer
// mode that the read-order tests below depend on).
std::vector<uint8_t> createTestMcap(
    uint64_t message_count = 10, bool chunked = true, bool with_message_index = true,
    const std::function<void(mcap::McapWriterOptions&)>& tweak_options = {}) {
  MemoryWritable writable;
  mcap::McapWriter writer;

  mcap::McapWriterOptions options("test_profile");
  options.compression = mcap::Compression::None;
  options.chunkSize = 1024;  // small, so a multi-message fixture spans many chunks
  options.noChunking = !chunked;
  options.noMessageIndex = !with_message_index;
  if (tweak_options) {
    tweak_options(options);
  }
  writer.open(writable, options);

  mcap::Schema schema;
  schema.name = "test_msg";
  schema.encoding = "json";
  schema.data.assign(reinterpret_cast<const std::byte*>("{}"), reinterpret_cast<const std::byte*>("{}") + 2);
  writer.addSchema(schema);

  mcap::Channel channel;
  channel.topic = "/test/topic";
  channel.schemaId = schema.id;
  channel.messageEncoding = "json";
  writer.addChannel(channel);

  mcap::Message msg;
  msg.channelId = channel.id;
  msg.sequence = 0;
  const char* data = R"({"value": 42})";
  msg.data = reinterpret_cast<const std::byte*>(data);
  msg.dataSize = std::strlen(data);

  for (uint64_t i = 0; i < message_count; i++) {
    msg.sequence = static_cast<uint32_t>(i);
    msg.publishTime = 1000000000 + i * 10000000;  // 1s + i*10ms
    msg.logTime = msg.publishTime;
    (void)writer.write(msg);
  }

  writer.close();
  return writable.data();
}

TEST(McapHelpersTest, ReadMcapBasic) {
  auto mcap_data = createTestMcap(5);
  MemoryReadable readable(mcap_data);

  mcap::McapReader reader;
  auto status = reader.open(readable);
  ASSERT_TRUE(status.ok()) << status.message;

  status = reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan);
  ASSERT_TRUE(status.ok()) << status.message;

  EXPECT_EQ(reader.schemas().size(), 1u);
  EXPECT_EQ(reader.channels().size(), 1u);

  auto stats = reader.statistics();
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->messageCount, 5u);
  EXPECT_EQ(stats->channelCount, 1u);
  EXPECT_EQ(stats->schemaCount, 1u);
}

TEST(McapHelpersTest, ReadSelectiveSummaryValid) {
  auto mcap_data = createTestMcap(10);
  MemoryReadable readable(mcap_data);

  McapSummaryInfo info;
  auto status = readSelectiveSummary(readable, info);

  // readSelectiveSummary needs SummaryOffset records, which minimal MCAP files may lack (the plugin falls back to the
  // full summary read then).
  if (!status.ok()) {
    EXPECT_TRUE(status.code == mcap::StatusCode::MissingStatistics || status.code == mcap::StatusCode::InvalidFooter)
        << "Unexpected error: " << status.message;
  } else {
    EXPECT_FALSE(info.schemas.empty());
    EXPECT_FALSE(info.channels.empty());
    EXPECT_TRUE(info.statistics.has_value());
    EXPECT_EQ(info.statistics->messageCount, 10u);
  }
}

TEST(McapHelpersTest, PopulateSummaryFromReader) {
  auto mcap_data = createTestMcap(3);
  MemoryReadable readable(mcap_data);

  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());

  McapSummaryInfo info;
  populateSummaryFromReader(reader, info);

  EXPECT_EQ(info.schemas.size(), 1u);
  EXPECT_EQ(info.channels.size(), 1u);
  EXPECT_TRUE(info.statistics.has_value());
  EXPECT_EQ(info.statistics->messageCount, 3u);

  auto& channel = info.channels.begin()->second;
  EXPECT_EQ(channel->topic, "/test/topic");
  EXPECT_EQ(channel->messageEncoding, "json");

  auto& schema = info.schemas.begin()->second;
  EXPECT_EQ(schema->name, "test_msg");
  EXPECT_EQ(schema->encoding, "json");
}

// Records every read, so a test can tell which parts of the file were touched.
class RecordingReadable : public MemoryReadable {
 public:
  using MemoryReadable::MemoryReadable;

  uint64_t read(std::byte** output, uint64_t offset, uint64_t size) override {
    const uint64_t n = MemoryReadable::read(output, offset, size);
    ranges.emplace_back(offset, offset + n);
    return n;
  }

  std::vector<std::pair<uint64_t, uint64_t>> ranges;
};

// [start, end) of the ChunkIndex group, from the summary's SummaryOffset records.
std::pair<uint64_t, uint64_t> chunkIndexGroup(const std::vector<uint8_t>& data) {
  MemoryReadable readable(data);
  mcap::Footer footer;
  EXPECT_TRUE(mcap::McapReader::ReadFooter(readable, data.size() - mcap::internal::FooterLength, &footer).ok());
  mcap::RecordReader records(readable, footer.summaryOffsetStart, data.size() - mcap::internal::FooterLength);
  while (auto record = records.next()) {
    mcap::SummaryOffset offset{};
    if (record->opcode == mcap::OpCode::SummaryOffset && mcap::McapReader::ParseSummaryOffset(*record, &offset).ok() &&
        offset.groupOpCode == mcap::OpCode::ChunkIndex) {
      return {offset.groupStart, offset.groupStart + offset.groupLength};
    }
  }
  ADD_FAILURE() << "no ChunkIndex SummaryOffset";
  return {0, 0};
}

TEST(McapCrcTest, MatchesIeeeCheckValueAndBytewiseUpdatesAtDispatchBoundaries) {
  using namespace mcap::internal;
  const auto* check = reinterpret_cast<const std::byte*>("123456789");
  EXPECT_EQ(crc32Final(crc32Update(CRC32_INIT, check, 9)), 0xcbf43926u);

  // The byte-at-a-time path is independent of CPU dispatch. Vary start alignment,
  // residual lengths and initial state, including incremental writer updates.
  std::array<std::byte, 4096 + 16> data{};
  std::mt19937 generator(456);
  for (auto& byte : data) {
    byte = static_cast<std::byte>(generator() & 255);
  }
  for (size_t alignment = 0; alignment < 16; ++alignment) {
    const auto* start = data.data() + alignment;
    uint32_t reference = CRC32_INIT;
    for (size_t n = 0; n <= 4096; ++n) {
      if (n != 0) {
        reference = crc32Update(reference, start + n - 1, 1);
      }
      if (n <= 256 || n >= 4080) {
        EXPECT_EQ(crc32Update(CRC32_INIT, start, n), reference);
        const auto prefix = crc32Update(CRC32_INIT, start, n / 3);
        EXPECT_EQ(crc32Update(prefix, start + n / 3, n - n / 3), reference);
      }
    }
  }
}

TEST(McapReaderTest, ReadsFooterAndSummaryOnceAndKeepsInclusiveByteRange) {
  const auto data = createTestMcap(200, true, true, [](auto& options) { options.chunkSize = 1; });
  RecordingReadable source(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  source.ranges.clear();
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
  ASSERT_GE(reader.chunkIndexes().size(), 200u);
  ASSERT_EQ(source.ranges.size(), 2u);
  EXPECT_EQ(source.ranges.back(), std::make_pair(reader.footer()->summaryStart, reader.footer()->summaryOffsetStart));
  const auto& chunk = reader.chunkIndexes().back();
  EXPECT_EQ(
      reader.byteRange(chunk.messageStartTime, chunk.messageStartTime),
      std::make_pair(chunk.chunkStartOffset, chunk.chunkStartOffset + chunk.chunkLength));
  EXPECT_EQ(reader.byteRange(chunk.messageEndTime + 1), std::make_pair(uint64_t{0}, uint64_t{0}));
}

TEST(McapReaderTest, LogTimeReadIgnoresDamagedMessageIndexRecords) {
  auto data = createTestMcap(50);
  MemoryReadable source(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
  const auto& chunk = reader.chunkIndexes().front();
  const auto index = chunk.chunkStartOffset + chunk.chunkLength;
  ASSERT_EQ(data.at(index), static_cast<uint8_t>(mcap::OpCode::MessageIndex));
  std::fill_n(data.data() + index + 1, 8, 0xff);
  mcap::ReadMessageOptions opts;
  opts.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
  mcap::Status problem;
  auto messages = reader.readMessages([&](const auto& status) { problem = status; }, opts);
  uint32_t count = 0;
  for (const auto& item : messages) {
    EXPECT_EQ(item.message.sequence, count++);
  }
  EXPECT_EQ(count, 50u);
  EXPECT_TRUE(problem.ok());
}

TEST(McapReaderTest, UnknownChannelIsAnErrorEvenWhenTopicFilterSelectsNothing) {
  auto data = createTestMcap();
  const auto [start, end] = chunkIndexGroup(data);
  // ChunkIndex header, four uint64 fields, then the length-prefixed channel map.
  const auto first_id = start + 9 + 4 * 8 + 4;
  ASSERT_LT(first_id, end);
  data.at(first_id) = 99;
  MemoryReadable source(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
  mcap::ReadMessageOptions opts;
  opts.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
  opts.topicFilter = [](auto) { return false; };
  mcap::Status problem;
  auto messages = reader.readMessages([&](const auto& status) { problem = status; }, opts);
  EXPECT_TRUE(messages.begin() == messages.end());
  EXPECT_EQ(problem.code, mcap::StatusCode::InvalidChannelId);
}

TEST(McapReaderTest, BadNestedOpcodeDoesNotDiscardLaterMessages) {
  auto data = createTestMcap(3, true, true, [](auto& opts) { opts.noChunkCRC = true; });
  MemoryReadable source(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
  const auto& chunk = reader.chunkIndexes().front();
  mcap::Record record;
  ASSERT_TRUE(mcap::McapReader::ReadRecord(source, chunk.chunkStartOffset + chunk.chunkLength, &record).ok());
  mcap::MessageIndex index;
  ASSERT_TRUE(mcap::McapReader::ParseMessageIndex(record, &index).ok());
  ASSERT_EQ(index.records.size(), 3u);
  const auto records = chunk.chunkStartOffset + chunk.chunkLength - chunk.compressedSize;
  data.at(records + index.records[1].second) = static_cast<uint8_t>(mcap::OpCode::Header);
  std::vector<uint32_t> sequences;
  int errors = 0;
  auto report = [&](const mcap::Status& s) {
    EXPECT_EQ(s.code, mcap::StatusCode::InvalidOpCode);
    ++errors;
  };
  for (const auto& item : reader.readMessages(report)) {
    sequences.push_back(item.message.sequence);
  }
  EXPECT_EQ(errors, 1);
  EXPECT_EQ(sequences, (std::vector<uint32_t>{0, 2}));
}

TEST(McapReaderTest, ZeroCrcMeansUnchecked) {
  auto data = createTestMcap(10, true, true, [](auto& opts) { opts.noChunkCRC = true; });
  MemoryReadable source(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  size_t count = 0;
  for (const auto& item : reader.readMessages([](const auto& s) { ADD_FAILURE() << s.message; })) {
    EXPECT_EQ(item.message.sequence, count++);
  }
  EXPECT_EQ(count, 10u);
}

TEST(McapWriterTest, RetainsFinalFlushFailureUntilReopened) {
  struct FailedSync : std::stringbuf {
    int sync() override {
      return -1;
    }
  } sink;
  std::ostream output(&sink);
  std::ostringstream good;
  mcap::McapWriter writer;
  const mcap::McapWriterOptions options("");
  writer.open(output, options);
  ASSERT_TRUE(writer.status().ok());
  writer.close();
  EXPECT_EQ(writer.status().code, mcap::StatusCode::WriteFailed);
  writer.open(good, options);
  writer.close();
  EXPECT_TRUE(writer.status().ok());
}

#ifdef __linux__
TEST(McapWriterTest, ReportsFullDeviceAfterBufferedWrites) {
  mcap::McapWriter writer;
  if (!std::filesystem::exists("/dev/full")) {
    GTEST_SKIP();
  }
  ASSERT_TRUE(writer.open("/dev/full", mcap::McapWriterOptions("")).ok());
  writer.close();
  EXPECT_EQ(writer.status().code, mcap::StatusCode::WriteFailed);
}
#endif

// The dialog needs schemas, channels and counts only: parsing the chunk indexes of a bag with one chunk per message
// (300k of them) would freeze the GUI for half a second per call.
TEST(McapReadChannelSummaryTest, DoesNotReadTheChunkIndexes) {
  const auto data = createTestMcap(
      /*message_count=*/200, /*chunked=*/true, /*with_message_index=*/true,
      [](mcap::McapWriterOptions& options) { options.chunkSize = 1; });
  const auto [index_start, index_end] = chunkIndexGroup(data);
  ASSERT_GT(index_end - index_start, 200u) << "fixture needs a chunk index to skip";

  RecordingReadable readable(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  readable.ranges.clear();

  McapSummaryInfo info;
  ASSERT_TRUE(readChannelSummary(reader, info).ok());

  EXPECT_EQ(info.schemas.size(), 1u);
  ASSERT_EQ(info.channels.size(), 1u);
  EXPECT_EQ(info.channels.begin()->second->topic, "/test/topic");
  ASSERT_TRUE(info.statistics.has_value());
  EXPECT_EQ(info.statistics->messageCount, 200u);
  EXPECT_EQ(info.statistics->channelMessageCounts.at(info.channels.begin()->first), 200u);

  const auto overlapping = std::count_if(readable.ranges.begin(), readable.ranges.end(), [&](const auto& range) {
    return range.first < index_end && range.second > index_start;
  });
  EXPECT_EQ(overlapping, 0) << "reads inside the chunk indexes [" << index_start << ", " << index_end << ")";
}

// The summaries below cannot be used by the selective read; the full read must still deliver the same channels and
// counts.
void expectChannelSummaryViaFallback(const std::vector<uint8_t>& data) {
  MemoryReadable readable(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());

  McapSummaryInfo info;
  ASSERT_TRUE(readChannelSummary(reader, info).ok());

  EXPECT_EQ(info.schemas.size(), 1u);
  ASSERT_EQ(info.channels.size(), 1u);
  EXPECT_EQ(info.channels.begin()->second->topic, "/test/topic");
  ASSERT_TRUE(info.statistics.has_value());
  EXPECT_EQ(info.statistics->messageCount, 20u);
  EXPECT_EQ(info.statistics->channelMessageCounts.at(info.channels.begin()->first), 20u);
}

TEST(McapReadChannelSummaryTest, FallsBackWithoutSummaryOffsets) {
  expectChannelSummaryViaFallback(
      createTestMcap(20, true, true, [](mcap::McapWriterOptions& options) { options.noSummaryOffsets = true; }));
}

TEST(McapReadChannelSummaryTest, FallsBackWithoutStatistics) {
  // The scan rebuilds the statistics the writer left out.
  expectChannelSummaryViaFallback(
      createTestMcap(20, true, true, [](mcap::McapWriterOptions& options) { options.noStatistics = true; }));
}

TEST(McapReadChannelSummaryTest, FallsBackWithoutASummary) {
  expectChannelSummaryViaFallback(
      createTestMcap(20, true, true, [](mcap::McapWriterOptions& options) { options.noSummary = true; }));
}

TEST(McapReadChannelSummaryTest, FallsBackWhenTheFooterIsDamaged) {
  auto data = createTestMcap(20);
  data[data.size() - 4] ^= 0xFF;  // trailing magic
  expectChannelSummaryViaFallback(data);
}

// Two channels with different message counts, so a lost one shows in the table and the counts.
std::vector<uint8_t> createTwoChannelMcap() {
  MemoryWritable writable;
  mcap::McapWriter writer;
  mcap::McapWriterOptions options("test_profile");
  options.compression = mcap::Compression::None;
  writer.open(writable, options);

  mcap::Schema schema("test_msg", "json", "{}");
  writer.addSchema(schema);
  mcap::Channel a("/a", "json", schema.id);
  mcap::Channel b("/b", "json", schema.id);
  writer.addChannel(a);
  writer.addChannel(b);

  const std::string payload = "{}";
  const std::pair<mcap::ChannelId, int> counts[] = {{a.id, 3}, {b.id, 5}};
  for (const auto& [channel_id, count] : counts) {
    for (int i = 0; i < count; ++i) {
      mcap::Message msg;
      msg.channelId = channel_id;
      msg.logTime = msg.publishTime = static_cast<mcap::Timestamp>(1000 + i);
      msg.data = reinterpret_cast<const std::byte*>(payload.data());
      msg.dataSize = payload.size();
      EXPECT_TRUE(writer.write(msg).ok());
    }
  }
  writer.close();
  return writable.data();
}

uint64_t readU64(const std::vector<uint8_t>& data, uint64_t pos) {
  uint64_t value = 0;
  std::memcpy(&value, data.data() + pos, sizeof(value));  // MCAP is little-endian, like the hosts that run this
  return value;
}

void writeU64(std::vector<uint8_t>& data, uint64_t pos, uint64_t value) {
  std::memcpy(data.data() + pos, &value, sizeof(value));
}

// File offset of the SummaryOffset record that describes the group of `group`.
uint64_t summaryOffsetRecordOf(const std::vector<uint8_t>& data, mcap::OpCode group) {
  MemoryReadable readable(data);
  mcap::Footer footer;
  EXPECT_TRUE(mcap::McapReader::ReadFooter(readable, data.size() - mcap::internal::FooterLength, &footer).ok());
  mcap::RecordReader records(readable, footer.summaryOffsetStart, data.size() - mcap::internal::FooterLength);
  while (auto record = records.next()) {
    mcap::SummaryOffset offset{};
    if (record->opcode == mcap::OpCode::SummaryOffset && mcap::McapReader::ParseSummaryOffset(*record, &offset).ok() &&
        offset.groupOpCode == group) {
      return records.curRecordOffset();
    }
  }
  ADD_FAILURE() << "no SummaryOffset record for the group";
  return 0;
}

// SummaryOffset body: group opcode (1), group start (8), group length (8), after the 9-byte record header.
constexpr uint64_t kGroupStartField = 9 + 1;
constexpr uint64_t kGroupLengthField = 9 + 1 + 8;

// Both channels, with their counts, whatever damage the summary has; and the selective read itself must
// refuse the file so the full read gets to run.
void expectBothChannels(const std::vector<uint8_t>& data) {
  {
    MemoryReadable readable(data);
    McapSummaryInfo selective;
    EXPECT_FALSE(readSelectiveSummary(readable, selective).ok()) << "a damaged summary must not pass as complete";
  }

  MemoryReadable readable(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  McapSummaryInfo info;
  ASSERT_TRUE(readChannelSummary(reader, info).ok());

  ASSERT_TRUE(info.statistics.has_value());
  std::unordered_map<std::string, uint64_t> count_by_topic;
  for (const auto& [id, channel] : info.channels) {
    count_by_topic[channel->topic] = info.statistics->channelMessageCounts.at(id);
  }
  EXPECT_EQ(count_by_topic, (std::unordered_map<std::string, uint64_t>{{"/a", 3}, {"/b", 5}}));
}

TEST(McapReadChannelSummaryTest, UndamagedTwoChannelFileIsReadSelectively) {
  const auto data = createTwoChannelMcap();
  MemoryReadable readable(data);
  McapSummaryInfo info;
  ASSERT_TRUE(readSelectiveSummary(readable, info).ok());
  EXPECT_EQ(info.channels.size(), 2u);
}

// A Channel record that does not parse must not be skipped: its topic would vanish from the picker.
TEST(McapReadChannelSummaryTest, ACorruptChannelRecordInTheSummaryFallsBack) {
  auto data = createTwoChannelMcap();
  const uint64_t offset_record = summaryOffsetRecordOf(data, mcap::OpCode::Channel);
  const uint64_t group_start = readU64(data, offset_record + kGroupStartField);
  const uint64_t second_record = group_start + 9 + readU64(data, group_start + 1);
  const uint64_t topic_length_field = second_record + 9 + 2 + 2;  // after the id and the schema id
  const uint32_t absurd = 0xFFFFFFFFu;
  std::memcpy(data.data() + topic_length_field, &absurd, sizeof(absurd));
  expectBothChannels(data);
}

// A SummaryOffset that stops short of the last Channel record drops it without any read error: only the
// Statistics count gives it away.
TEST(McapReadChannelSummaryTest, AChannelGroupCutShortFallsBack) {
  auto data = createTwoChannelMcap();
  const uint64_t offset_record = summaryOffsetRecordOf(data, mcap::OpCode::Channel);
  const uint64_t group_start = readU64(data, offset_record + kGroupStartField);
  writeU64(data, offset_record + kGroupLengthField, 9 + readU64(data, group_start + 1));  // first record only
  expectBothChannels(data);
}

TEST(McapReadChannelSummaryTest, AChannelGroupRunningPastTheSummaryFallsBack) {
  auto data = createTwoChannelMcap();
  const uint64_t offset_record = summaryOffsetRecordOf(data, mcap::OpCode::Channel);
  writeU64(data, offset_record + kGroupLengthField, readU64(data, offset_record + kGroupLengthField) + 100000);
  expectBothChannels(data);
}

// Two SummaryOffset records for one opcode, each covering part of the channels (a writer that emits the
// group in two runs): the first run's channels must not be lost to the last record.
TEST(McapReadChannelSummaryTest, ChannelGroupsSplitAcrossTwoSummaryOffsetsAreBothRead) {
  auto data = createTwoChannelMcap();
  const uint64_t offset_record = summaryOffsetRecordOf(data, mcap::OpCode::Channel);
  const uint64_t group_start = readU64(data, offset_record + kGroupStartField);
  const uint64_t group_length = readU64(data, offset_record + kGroupLengthField);
  const uint64_t first_length = 9 + readU64(data, group_start + 1);
  writeU64(data, offset_record + kGroupLengthField, first_length);

  std::vector<uint8_t> second(9 + 17, 0);
  second[0] = static_cast<uint8_t>(mcap::OpCode::SummaryOffset);
  writeU64(second, 1, 17);
  second[9] = static_cast<uint8_t>(mcap::OpCode::Channel);
  writeU64(second, 9 + 1, group_start + first_length);
  writeU64(second, 9 + 1 + 8, group_length - first_length);
  data.insert(data.end() - static_cast<std::ptrdiff_t>(mcap::internal::FooterLength), second.begin(), second.end());

  MemoryReadable readable(data);
  McapSummaryInfo info;
  ASSERT_TRUE(readSelectiveSummary(readable, info).ok());
  EXPECT_EQ(info.channels.size(), 2u);
}

// Some writers count only the channels that hold messages in Statistics: that is no reason to fall back.
TEST(McapReadChannelSummaryTest, MoreChannelsThanStatisticsCountsIsStillReadSelectively) {
  auto data = createTwoChannelMcap();
  const uint64_t stats_start = readU64(data, summaryOffsetRecordOf(data, mcap::OpCode::Statistics) + kGroupStartField);
  const uint32_t one = 1;
  // Statistics body: message_count (u64), schema_count (u16), channel_count (u32).
  std::memcpy(data.data() + stats_start + 9 + 8 + 2, &one, sizeof(one));

  MemoryReadable readable(data);
  McapSummaryInfo info;
  ASSERT_TRUE(readSelectiveSummary(readable, info).ok());
  EXPECT_EQ(info.channels.size(), 2u);
  EXPECT_EQ(info.statistics->channelCount, 1u);
}

TEST(McapReadChannelSummaryTest, FailsOnAReaderThatWasNotOpened) {
  mcap::McapReader reader;
  McapSummaryInfo info;
  EXPECT_FALSE(readChannelSummary(reader, info).ok());
}

TEST(McapHelpersTest, ReadMessagesIteration) {
  auto mcap_data = createTestMcap(5);
  MemoryReadable readable(mcap_data);

  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());

  uint64_t count = 0;
  for (const auto& msg_view : reader.readMessages()) {
    EXPECT_EQ(msg_view.channel->topic, "/test/topic");
    EXPECT_GT(msg_view.message.logTime, 0u);
    count++;
  }
  EXPECT_EQ(count, 5u);
}

TEST(McapHelpersTest, McapWithMultipleChannels) {
  MemoryWritable writable;
  mcap::McapWriter writer;

  mcap::McapWriterOptions options("test");
  writer.open(writable, options);

  mcap::Schema schema1;
  schema1.name = "type_a";
  schema1.encoding = "json";
  schema1.data.assign(reinterpret_cast<const std::byte*>("{}"), reinterpret_cast<const std::byte*>("{}") + 2);
  writer.addSchema(schema1);

  mcap::Schema schema2;
  schema2.name = "type_b";
  schema2.encoding = "json";
  schema2.data.assign(reinterpret_cast<const std::byte*>("{}"), reinterpret_cast<const std::byte*>("{}") + 2);
  writer.addSchema(schema2);

  mcap::Channel channel1;
  channel1.topic = "/sensor/imu";
  channel1.schemaId = schema1.id;
  channel1.messageEncoding = "json";
  writer.addChannel(channel1);

  mcap::Channel channel2;
  channel2.topic = "/sensor/gps";
  channel2.schemaId = schema2.id;
  channel2.messageEncoding = "json";
  writer.addChannel(channel2);

  mcap::Message msg;
  const char* data = "{}";
  msg.data = reinterpret_cast<const std::byte*>(data);
  msg.dataSize = 2;

  for (int i = 0; i < 3; i++) {
    msg.channelId = channel1.id;
    msg.publishTime = msg.logTime = static_cast<uint64_t>(i) * 1000000;
    (void)writer.write(msg);

    msg.channelId = channel2.id;
    msg.publishTime = msg.logTime = static_cast<uint64_t>(i) * 1000000 + 500000;
    (void)writer.write(msg);
  }

  writer.close();
  auto mcap_data = writable.data();

  MemoryReadable readable(mcap_data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());

  EXPECT_EQ(reader.schemas().size(), 2u);
  EXPECT_EQ(reader.channels().size(), 2u);

  auto stats = reader.statistics();
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->messageCount, 6u);
  EXPECT_EQ(stats->channelCount, 2u);

  McapSummaryInfo info;
  populateSummaryFromReader(reader, info);
  EXPECT_EQ(info.channels.size(), 2u);
}

TEST(McapHelpersTest, EmptyMcap) {
  MemoryWritable writable;
  mcap::McapWriter writer;

  mcap::McapWriterOptions options("test");
  writer.open(writable, options);
  writer.close();

  auto mcap_data = writable.data();
  MemoryReadable readable(mcap_data);

  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());

  EXPECT_TRUE(reader.schemas().empty());
  EXPECT_TRUE(reader.channels().empty());

  auto stats = reader.statistics();
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->messageCount, 0u);
}

TEST(McapReaderTest, RecoveryIgnoresDamagedChunkRange) {
  auto data = createTestMcap(100);
  MemoryReadable source(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
  auto& chunk = const_cast<mcap::ChunkIndex&>(reader.chunkIndexes().front());
  ++chunk.chunkStartOffset;
  mcap::ReadMessageOptions opts;
  opts.readOrder = mcap::ReadMessageOptions::ReadOrder::FileOrder;
  opts.skipUnselectedChunks = false;
  size_t delivered = 0;
  auto fail = [](const auto& status) { ADD_FAILURE() << status.message; };
  for (const auto& item : reader.readMessages(fail, opts)) {
    EXPECT_EQ(item.message.sequence, delivered++);
  }
  EXPECT_EQ(delivered, 100u);
}

TEST(McapReaderTest, FullFileScanChecksFooterAfterDeliveringMessages) {
  for (int damage = 0; damage < 5; ++damage) {
    SCOPED_TRACE(damage);
    auto data = createTestMcap(10, false, true, [](auto& opts) { opts.noSummary = true; });
    if (damage == 1) {
      data.back() ^= 1;
    }
    if (damage == 2) {
      data.pop_back();
    }
    if (damage == 3) {
      data.push_back(0);
    }
    if (damage == 4) {
      data.resize(data.size() - mcap::internal::FooterLength);
    }
    MemoryReadable source(data);
    mcap::McapReader reader;
    ASSERT_TRUE(reader.open(source).ok());
    size_t delivered = 0;
    std::vector<mcap::StatusCode> problems;
    for (const auto& item : reader.readMessages([&](const auto& status) {
           EXPECT_EQ(delivered, 10u);
           problems.push_back(status.code);
         })) {
      EXPECT_FALSE(item.messageOffset.chunkOffset.has_value());
      EXPECT_EQ(data.at(item.messageOffset.offset), static_cast<uint8_t>(mcap::OpCode::Message));
      ++delivered;
    }
    EXPECT_EQ(delivered, 10u);
    mcap::TypedRecordReader records(source, sizeof(mcap::Magic));
    while (records.next()) {}
    EXPECT_EQ(records.status().ok(), damage == 0);
    if (!damage) {
      EXPECT_TRUE(problems.empty());
    } else {
      ASSERT_EQ(problems.size(), 1u);
      EXPECT_EQ(problems.front(), damage <= 2 ? mcap::StatusCode::MagicMismatch : mcap::StatusCode::InvalidFile);
    }
  }
}

TEST(McapReaderTest, LogTimeScanRejectsMalformedNestedLengths) {
  for (uint64_t length : {uint64_t{21}, UINT64_MAX}) {
    auto data = createTestMcap(3, true, false, [](auto& opts) { opts.noChunkCRC = true; });
    MemoryReadable source(data);
    mcap::McapReader reader;
    ASSERT_TRUE(reader.open(source).ok());
    ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
    const auto& chunk = reader.chunkIndexes().front();
    auto view = reader.readMessages([](const auto& status) { ADD_FAILURE() << status.message; });
    auto it = view.begin();
    ASSERT_NE(it, view.end());
    ASSERT_EQ(it->messageOffset.chunkOffset, chunk.chunkStartOffset);
    const auto offset = chunk.chunkStartOffset + chunk.chunkLength - chunk.compressedSize + it->messageOffset.offset;
    ASSERT_EQ(data.at(offset), static_cast<uint8_t>(mcap::OpCode::Message));
    for (size_t i = 0; i < 8; ++i) {
      data.at(offset + 1 + i) = static_cast<uint8_t>(length >> (8 * i));
    }
    mcap::ReadMessageOptions opts;
    opts.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
    mcap::Status problem;
    auto messages = reader.readMessages([&](const auto& status) { problem = status; }, opts);
    EXPECT_TRUE(messages.begin() == messages.end());
    EXPECT_EQ(problem.code, mcap::StatusCode::InvalidRecord);
  }
}

// Messages actually delivered by an iteration in the given read order.
uint64_t countDeliveredMessages(mcap::McapReader& reader, mcap::ReadMessageOptions::ReadOrder order) {
  mcap::ReadMessageOptions opts;
  opts.readOrder = order;
  uint64_t count = 0;
  auto view = reader.readMessages([](const mcap::Status&) {}, opts);
  for (auto it = view.begin(); it != view.end(); ++it) {
    ++count;
  }
  return count;
}

TEST(McapMessageIndexTest, ScannedIndexesIncludeChunkExtensionFields) {
  auto data = createTestMcap(100, true, false);
  MemoryReadable source(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
  ASSERT_GT(reader.chunkIndexes().size(), 2u);
  const auto chunk = reader.chunkIndexes()[1];
  const auto end = chunk.chunkStartOffset + chunk.chunkLength;
  writeU64(data, chunk.chunkStartOffset + 1, chunk.chunkLength - 9 + 1);
  data.insert(data.begin() + static_cast<std::ptrdiff_t>(end), uint8_t{0});
  mcap::McapReader recovered;
  ASSERT_TRUE(recovered.open(source).ok());
  ASSERT_TRUE(recovered.readSummary(mcap::ReadSummaryMethod::ForceScan).ok());
  ASSERT_GT(recovered.chunkIndexes().size(), 2u);
  EXPECT_EQ(recovered.chunkIndexes()[1].chunkLength, chunk.chunkLength + 1);
  EXPECT_EQ(countDeliveredMessages(recovered, mcap::ReadMessageOptions::ReadOrder::LogTimeOrder), 100u);
}

TEST(McapMessageIndexTest, CutFirstChunkReportsProblemWithoutRejectingEmptySplit) {
  auto data = createTestMcap(100);
  MemoryReadable source(data);
  mcap::McapReader original;
  ASSERT_TRUE(original.open(source).ok());
  ASSERT_TRUE(original.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
  const auto& chunk = original.chunkIndexes().front();
  data.resize(chunk.chunkStartOffset + chunk.chunkLength - 1);
  mcap::McapReader recovered;
  ASSERT_TRUE(recovered.open(source).ok());
  mcap::Status problem;
  ASSERT_TRUE(
      recovered.readSummary(mcap::ReadSummaryMethod::AllowFallbackScan, [&](const auto& status) { problem = status; })
          .ok());
  EXPECT_EQ(problem.code, mcap::StatusCode::InvalidRecord);
  EXPECT_EQ(recovered.statistics()->messageCount, 0u);
}

TEST(McapMessageIndexTest, ScannedMixedFileKeepsStandaloneMessages) {
  auto data = createTestMcap(100, true, false);
  MemoryReadable source(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
  const auto& last = reader.chunkIndexes().back();
  const auto end = last.chunkStartOffset + last.chunkLength;
  auto view = reader.readMessages([](const auto& status) { ADD_FAILURE() << status.message; });
  auto it = view.begin();
  ASSERT_NE(it, view.end());
  const auto& first = reader.chunkIndexes().front();
  const auto start = first.chunkStartOffset + first.chunkLength - first.compressedSize + it->messageOffset.offset;
  const auto length = 9 + readU64(data, start + 1);
  const std::vector<uint8_t> standalone(data.data() + start, data.data() + start + length);
  data.insert(data.begin() + static_cast<std::ptrdiff_t>(end), standalone.begin(), standalone.end());
  mcap::McapReader recovered;
  ASSERT_TRUE(recovered.open(source).ok());
  ASSERT_TRUE(recovered.readSummary(mcap::ReadSummaryMethod::ForceScan).ok());
  EXPECT_FALSE(recovered.canReadInLogTimeOrder());
  EXPECT_EQ(countDeliveredMessages(recovered, mcap::ReadMessageOptions::ReadOrder::FileOrder), 101u);
  EXPECT_EQ(countDeliveredMessages(recovered, mcap::ReadMessageOptions::ReadOrder::LogTimeOrder), 0u);
}

TEST(McapMessageIndexTest, UnchunkedRecordingLacksMessageIndexes) {
  auto data = createTestMcap(/*message_count=*/10, /*chunked=*/false);
  MemoryReadable readable(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::AllowFallbackScan).ok());

  EXPECT_TRUE(reader.chunkIndexes().empty());
  EXPECT_FALSE(reader.canReadInLogTimeOrder());
}

TEST(McapMessageIndexTest, ChunkedRecordingWithIndexesHasThem) {
  auto data = createTestMcap(/*message_count=*/400);
  MemoryReadable readable(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::AllowFallbackScan).ok());

  ASSERT_FALSE(reader.chunkIndexes().empty());
  EXPECT_TRUE(reader.canReadInLogTimeOrder());
  // Healthy indexed recordings keep the fast path.
  EXPECT_EQ(countDeliveredMessages(reader, mcap::ReadMessageOptions::ReadOrder::LogTimeOrder), 400u);
}

TEST(McapMessageIndexTest, ValidRecordingWrittenWithoutMessageIndexes) {
  auto data = createTestMcap(/*message_count=*/400, /*chunked=*/true, /*with_message_index=*/false);
  MemoryReadable readable(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::AllowFallbackScan).ok());

  ASSERT_FALSE(reader.chunkIndexes().empty()) << "chunk indexes exist; only message indexes are absent";
  EXPECT_TRUE(reader.canReadInLogTimeOrder());
  EXPECT_EQ(countDeliveredMessages(reader, mcap::ReadMessageOptions::ReadOrder::LogTimeOrder), 400u);
}

// Damaging the trailing magic forces readSummary() down the fallback scan, which synthesizes chunk indexes with
// messageIndexLength == 0.
TEST(McapMessageIndexTest, SummaryReconstructedByFallbackScanLacksIndexes) {
  auto data = createTestMcap(/*message_count=*/400);
  ASSERT_GT(data.size(), 8u);
  data[data.size() - 4] ^= 0xFF;  // corrupt the trailing magic

  MemoryReadable readable(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok()) << "leading magic is intact, so open() must succeed";
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::AllowFallbackScan).ok());

  EXPECT_FALSE(reader.footer().has_value()) << "footer is unreadable, summary came from the scan";
  ASSERT_FALSE(reader.chunkIndexes().empty()) << "the scan synthesized chunk indexes";
  EXPECT_TRUE(reader.canReadInLogTimeOrder());
}

TEST(McapMessageIndexTest, FileOrderRecoversMessagesWithoutMessageIndexes) {
  auto data = createTestMcap(/*message_count=*/400, /*chunked=*/true, /*with_message_index=*/false);
  MemoryReadable readable(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::AllowFallbackScan).ok());

  ASSERT_TRUE(reader.canReadInLogTimeOrder());
  EXPECT_EQ(countDeliveredMessages(reader, mcap::ReadMessageOptions::ReadOrder::FileOrder), 400u);
}

// The same recovery, end to end, for a footer-damaged recording.
TEST(McapMessageIndexTest, FileOrderRecoversFooterDamagedRecording) {
  auto data = createTestMcap(/*message_count=*/400);
  data[data.size() - 4] ^= 0xFF;

  MemoryReadable readable(data);
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(readable).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::AllowFallbackScan).ok());

  ASSERT_TRUE(reader.canReadInLogTimeOrder());
  EXPECT_EQ(countDeliveredMessages(reader, mcap::ReadMessageOptions::ReadOrder::LogTimeOrder), 400u);
  EXPECT_EQ(countDeliveredMessages(reader, mcap::ReadMessageOptions::ReadOrder::FileOrder), 400u);
}

// The rule that reports an import as a success, a partial recovery or a failure lives in classifyImportOutcome rather
// than inline in McapSource::importData, which needs a live runtime host to test.

TEST(ImportOutcome, CleanRunWithAcceptedMessagesSucceeds) {
  EXPECT_EQ(
      classifyImportOutcome(/*view_status_ok=*/true, /*pushed=*/10, /*accepted=*/10, /*stop_requested=*/false),
      ImportOutcome::kSuccess);
}

// A selection whose topics hold no messages is not an error: the reader offered nothing.
TEST(ImportOutcome, CleanRunOfferingNothingSucceeds) {
  EXPECT_EQ(classifyImportOutcome(true, /*pushed=*/0, /*accepted=*/0, false), ImportOutcome::kSuccess);
}

// The trap this rule exists for: the reader finishes cleanly but every push was rejected. Below
// kMaxConsecutivePushFailures nothing aborts the run, so the load would be announced as a success over an empty
// dataset.
TEST(ImportOutcome, CleanRunWithEverythingRejectedFails) {
  EXPECT_EQ(classifyImportOutcome(true, /*pushed=*/50, /*accepted=*/0, false), ImportOutcome::kFailed);
}

// Independent of Statistics, which may be absent, empty or untruthful: one push proves the reader offered data.
TEST(ImportOutcome, RejectionFailureDoesNotDependOnMessageCounts) {
  EXPECT_EQ(classifyImportOutcome(true, /*pushed=*/1, /*accepted=*/0, false), ImportOutcome::kFailed);
}

TEST(ImportOutcome, FailedViewWithNothingAcceptedFails) {
  EXPECT_EQ(
      classifyImportOutcome(/*view_status_ok=*/false, /*pushed=*/0, /*accepted=*/0, false), ImportOutcome::kFailed);
}

// Data that did land is kept, but the caller must tell the user the dataset is incomplete.
TEST(ImportOutcome, FailedViewWithSomeAcceptedIsPartial) {
  EXPECT_EQ(classifyImportOutcome(false, /*pushed=*/10, /*accepted=*/4, false), ImportOutcome::kPartial);
}

// A cancel is never a failure nor a partial-recovery warning: the truncation was requested.
TEST(ImportOutcome, CancelIsNeverAFailure) {
  EXPECT_EQ(
      classifyImportOutcome(true, /*pushed=*/50, /*accepted=*/0, /*stop_requested=*/true), ImportOutcome::kSuccess);
  EXPECT_EQ(
      classifyImportOutcome(false, /*pushed=*/50, /*accepted=*/7, /*stop_requested=*/true), ImportOutcome::kSuccess);
}

// The summary advertised message indexes but the index records are unreadable and nothing came out: a serial
// file-order scan ignores message indexes and can still recover the file.
TEST(ShouldRetryInFileOrder, FailedReadThatProducedNothingIsRetried) {
  EXPECT_TRUE(shouldRetryInFileOrder(
      /*view_status_ok=*/false, /*pushed=*/0, /*accepted=*/0,
      /*stop_requested=*/false));
}

// Re-reading would push the already-accepted messages a second time.
TEST(ShouldRetryInFileOrder, NeverRetryOnceDataHasLanded) {
  EXPECT_FALSE(shouldRetryInFileOrder(false, /*pushed=*/5, /*accepted=*/5, false));
}

// The reader worked and the host refused the data; a different read order
// cannot change that.
TEST(ShouldRetryInFileOrder, NoRetryWhenPushesWereRejected) {
  EXPECT_FALSE(shouldRetryInFileOrder(false, /*pushed=*/5, /*accepted=*/0, false));
}

TEST(ShouldRetryInFileOrder, NoRetryOnSuccessOrCancel) {
  EXPECT_FALSE(shouldRetryInFileOrder(/*view_status_ok=*/true, 0, 0, false));
  EXPECT_FALSE(shouldRetryInFileOrder(false, 0, 0, /*stop_requested=*/true));
}

// LinearMessageView::onMessage reports these per message and keeps iterating, so one stray record must not turn a
// complete import into "partially recovered".
TEST(ProblemIsTerminal, PerMessageProblemsAreRecoverable) {
  EXPECT_FALSE(problemIsTerminal(mcap::StatusCode::InvalidChannelId));
  EXPECT_FALSE(problemIsTerminal(mcap::StatusCode::InvalidSchemaId));
}

TEST(ProblemIsTerminal, EverythingElseEndsTheScan) {
  EXPECT_TRUE(problemIsTerminal(mcap::StatusCode::DecompressionFailed));
  EXPECT_TRUE(problemIsTerminal(mcap::StatusCode::InvalidRecord));
  EXPECT_TRUE(problemIsTerminal(mcap::StatusCode::ReadFailed));
  EXPECT_TRUE(problemIsTerminal(mcap::StatusCode::NoMessageIndexesAvailable));
}

TEST(ProgressTotal, CountsOnlySelectedChannels) {
  mcap::Statistics stats;
  stats.messageCount = 300;
  stats.channelMessageCounts = {{1, 100}, {2, 200}};
  EXPECT_EQ(progressTotal(stats, {1}), 100u);
  EXPECT_EQ(progressTotal(stats, {1, 2}), 300u);
}

// channelMessageCounts is optional in a Statistics record. Summing an empty
// map yields 0, which pins the progress bar at zero for the whole import; the
// file-wide count is too large for a subset selection but at least moves.
TEST(ProgressTotal, FallsBackToMessageCountWhenPerChannelCountsAreMissing) {
  mcap::Statistics stats;
  stats.messageCount = 4200;
  stats.channelMessageCounts.clear();
  EXPECT_EQ(progressTotal(stats, {1, 2}), 4200u);
}

// A channel the map does know about is authoritative — no fallback, even
// though other selected channels are unattributed.
TEST(ProgressTotal, NoFallbackWhenAtLeastOneChannelIsAttributed) {
  mcap::Statistics stats;
  stats.messageCount = 4200;
  stats.channelMessageCounts = {{1, 7}};
  EXPECT_EQ(progressTotal(stats, {1, 2}), 7u);
}

// Nothing selected means nothing to measure; the file-wide count would give a
// bar that can never fill.
TEST(ProgressTotal, EmptySelectionIsZeroNotTheFileTotal) {
  mcap::Statistics stats;
  stats.messageCount = 4200;
  stats.channelMessageCounts = {{1, 100}};
  EXPECT_EQ(progressTotal(stats, {}), 0u);
}

// Schema ids are 1-based, so 0 is the spec's "no schema" sentinel (schemaless JSON), not a dangling reference.
TEST(IsSchemaless, ZeroIsTheNoSchemaSentinel) {
  EXPECT_TRUE(isSchemaless(0));
  EXPECT_FALSE(isSchemaless(1));
  EXPECT_FALSE(isSchemaless(42));
}

TEST(Rosbag2Metadata, ParsesStorageAndFileListFromRealLayout) {
  // Trimmed from a real `ros2 bag record --max-bag-size` output; the QoS
  // block-list and the `files:` section must not leak into the file list.
  const auto meta = parseRosbag2Metadata(
      "rosbag2_bagfile_information:\r\n"
      "  version: 9\n"
      "  storage_identifier: mcap\n"
      "  topics_with_message_count:\n"
      "    - topic_metadata:\n"
      "        name: /chatter\n"
      "        offered_qos_profiles:\n"
      "          - history: keep_last\n"
      "  relative_file_paths:\n"
      "    - bag_0.mcap\n"
      "    - \"bag 1.mcap\"\n"
      "  files:\n"
      "    - path: bag_0.mcap\n");
  EXPECT_TRUE(meta.is_rosbag2);
  EXPECT_EQ(meta.storage_identifier, "mcap");
  EXPECT_EQ(meta.relative_file_paths, (std::vector<std::string>{"bag_0.mcap", "bag 1.mcap"}));
}

TEST(Rosbag2Metadata, PlainMcapResolvesToItself) {
  const auto files = resolveRecordingFiles("/some/where/rec.mcap");
  EXPECT_TRUE(files.error.empty());
  EXPECT_EQ(files.paths, (std::vector<std::string>{"/some/where/rec.mcap"}));
}

TEST(Rosbag2Metadata, RejectsNonMcapBags) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "pj_mcap_resolve_test";
  fs::create_directories(dir);
  const auto resolve = [&](const std::string& yaml) {
    std::ofstream(dir / "metadata.yaml", std::ios::binary) << yaml;
    return resolveRecordingFiles((dir / "metadata.yaml").string());
  };

  // sqlite3 storage, by identifier.
  EXPECT_NE(
      resolve(
          "rosbag2_bagfile_information:\n  storage_identifier: sqlite3\n  relative_file_paths:\n"
          "    - b_0.db3\n")
          .error.find("sqlite3"),
      std::string::npos);
  // Old bags without a storage identifier: the .db3 file itself is refused.
  EXPECT_NE(
      resolve("rosbag2_bagfile_information:\n  relative_file_paths:\n    - b_0.db3\n").error.find("b_0.db3"),
      std::string::npos);
  // Per-file compressed MCAP splits.
  EXPECT_FALSE(resolve(
                   "rosbag2_bagfile_information:\n  storage_identifier: mcap\n  relative_file_paths:\n"
                   "    - b_0.mcap.zstd\n")
                   .error.empty());
  // Some other YAML entirely.
  EXPECT_FALSE(resolve("foo: bar\n").error.empty());
  // Listed split missing on disk.
  EXPECT_NE(
      resolve(
          "rosbag2_bagfile_information:\n  storage_identifier: mcap\n  relative_file_paths:\n"
          "    - gone.mcap\n")
          .error.find("missing"),
      std::string::npos);

  // Happy path: resolved against the yaml's folder, in listed order.
  std::ofstream(dir / "b_1.mcap") << "x";
  std::ofstream(dir / "b_0.mcap") << "x";
  const auto ok = resolve(
      "rosbag2_bagfile_information:\n  storage_identifier: mcap\n  relative_file_paths:\n"
      "    - b_1.mcap\n    - b_0.mcap\n");
  EXPECT_TRUE(ok.error.empty()) << ok.error;
  EXPECT_EQ(ok.paths, (std::vector<std::string>{(dir / "b_1.mcap").string(), (dir / "b_0.mcap").string()}));

  fs::remove_all(dir);
}

// A file past 2 GiB: FileReader must report its full size and seek past 2^31 both ways.
// On a 64-bit host this passes either way; it fails on 32-bit-long targets (wasm32) without
// the 64-bit offset patch, which the offset_type static_assert also enforces at compile time.
TEST(McapFileReader, ReadsPastTwoGiB) {
#ifdef _WIN32
  GTEST_SKIP() << "NTFS files are not sparse by default; this would write 3 GiB";
#else
  namespace fs = std::filesystem;
  const fs::path path = fs::temp_directory_path() / ("pj_mcap_3gib_" + std::to_string(::getpid()) + ".bin");
  constexpr uint64_t kOffset = uint64_t{3} << 30;
  const char marker[8] = {'P', 'J', '4', '-', '3', 'G', 'i', 'B'};
  {
    std::ofstream out(path, std::ios::binary);
    out.write("head", 4);
    out.seekp(static_cast<std::streamoff>(kOffset));
    out.write(marker, sizeof(marker));
    if (!out) {
      fs::remove(path);
      GTEST_SKIP() << "file system cannot hold a sparse 3 GiB file";
    }
  }
  std::FILE* file = std::fopen(path.string().c_str(), "rb");
  ASSERT_NE(file, nullptr);
  {
    mcap::FileReader reader(file);
    EXPECT_EQ(reader.size(), kOffset + sizeof(marker));

    std::byte* data = nullptr;
    ASSERT_EQ(reader.read(&data, kOffset, sizeof(marker)), sizeof(marker));
    EXPECT_EQ(std::memcmp(data, marker, sizeof(marker)), 0);

    ASSERT_EQ(reader.read(&data, 0, 4), 4u);
    EXPECT_EQ(std::memcmp(data, "head", 4), 0);
  }
  std::fclose(file);
  fs::remove(path);
#endif
}

}  // namespace
