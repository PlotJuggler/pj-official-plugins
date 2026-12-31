// mcap::MessageByteStore: the hot/cold lazy message-byte layer on top of the vendored ParallelReader. The cold path
// opens the file by path, so these tests write a real temporary MCAP file instead of using an in-memory buffer.

#define MCAP_IMPLEMENTATION
#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mcap/message_byte_store.hpp>
#include <mcap/parallel_reader.hpp>
#include <mcap/unchunked_payload_store.hpp>
#include <mcap/writer.hpp>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#else
#include <process.h>
#define getpid _getpid
#endif

namespace {

// One message's ground truth and the fetcher bound to it during iteration.
struct Item {
  mcap::ChannelId channel_id = 0;
  mcap::Timestamp log_time = 0;
  uint64_t chunk_start = 0;
  mcap::ByteOffset within_chunk = 0;
  std::vector<uint8_t> expected;
  mcap::MessageByteFetcher fetcher;
};

std::vector<uint8_t> makePayload(unsigned channel, unsigned seq) {
  // Distinct, variable-length content so a mis-mapped fetch is caught.
  std::string s = "payload|ch=" + std::to_string(channel) + "|seq=" + std::to_string(seq) + "|";
  s.append(seq % 7 + 1, static_cast<char>('A' + (seq % 26)));
  return std::vector<uint8_t>(s.begin(), s.end());
}

// Many-chunk fixture for the residency test: `count` messages of `payload_bytes` each on one channel, a small chunkSize
// so each chunk holds few messages. The decompressed size deliberately dwarfs the in-flight byte budget, so a retention
// regression shows up as inflated peak residency.
void writeManyChunkFixture(const std::string& path, size_t count, size_t payload_bytes) {
  mcap::McapWriter writer;
  mcap::McapWriterOptions options("");
  options.compression = mcap::Compression::Zstd;
  options.chunkSize = payload_bytes;  // Close each chunk after one message.
  ASSERT_TRUE(writer.open(path, options).ok());
  mcap::Schema schema("test/Raw", "raw", mcap::ByteArray{});
  writer.addSchema(schema);
  mcap::Channel chan("/topic/big", "raw", schema.id);
  writer.addChannel(chan);
  std::vector<uint8_t> payload(payload_bytes);
  for (size_t i = 0; i < count; ++i) {
    for (size_t b = 0; b < payload_bytes; ++b) {
      payload[b] = static_cast<uint8_t>((i * 131u + b * 7u) & 0xFFu);  // varied, checkable
    }
    mcap::Message m;
    m.channelId = chan.id;
    m.sequence = static_cast<uint32_t>(i);
    m.logTime = 1'000'000'000ULL + i * 1'000'000ULL;
    m.publishTime = m.logTime;
    m.dataSize = payload.size();
    m.data = reinterpret_cast<const std::byte*>(payload.data());
    ASSERT_TRUE(writer.write(m).ok());
  }
  writer.close();
}

class MessageByteStoreTest : public ::testing::Test {
 protected:
  void SetUp() override {
    static std::atomic<int> counter{0};
    path_ = (std::filesystem::temp_directory_path() / ("pj_mbs_" + std::to_string(counter.fetch_add(1)) + ".mcap"))
                .string();
    writeFixture();
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }

  // Writes a chunked MCAP with two channels and a deliberate duplicate-(channel, logTime) collision. The default small
  // chunkSize forces several chunks; the writer stores a chunk under 1 KiB uncompressed unless `force` is set.
  void writeFixture(
      mcap::Compression compression = mcap::Compression::Zstd, bool force = false, uint64_t chunk_size = 256,
      bool grouped = false, bool no_index = false, bool no_crc = false) {
    mcap::McapWriter writer;
    mcap::McapWriterOptions options("");
    options.compression = compression;
    options.forceCompression = force;
    options.noMessageIndex = no_index;
    options.noChunkCRC = no_crc;
    options.chunkSize = chunk_size;
    ASSERT_TRUE(writer.open(path_, options).ok());

    mcap::Schema schema("test/Raw", "raw", mcap::ByteArray{});
    writer.addSchema(schema);
    mcap::Channel chan_a("/topic/a", "raw", schema.id);
    writer.addChannel(chan_a);
    mcap::Channel chan_b("/topic/b", "raw", schema.id);
    writer.addChannel(chan_b);
    channel_a_ = chan_a.id;
    channel_b_ = chan_b.id;

    auto emit = [&](mcap::ChannelId ch, uint32_t seq, mcap::Timestamp ts) {
      auto payload = makePayload(static_cast<unsigned>(ch), seq);
      mcap::Message m;
      m.channelId = ch;
      m.sequence = seq;
      m.logTime = ts;
      m.publishTime = ts;
      m.dataSize = payload.size();
      m.data = reinterpret_cast<const std::byte*>(payload.data());
      ASSERT_TRUE(writer.write(m).ok());
    };

    uint32_t seq = 0;
    for (uint32_t i = 0; i < 12; ++i) {
      const mcap::Timestamp ts = 1'000'000'000ULL + i * 1'000'000ULL;
      emit(channel_a_, seq++, ts);
      if (!grouped) {
        emit(channel_b_, seq++, ts);
      }
    }
    if (grouped) {
      writer.closeLastChunk();
      for (uint32_t i = 0; i < 12; ++i) {
        // Deliberately descending inside each chunk to distinguish byte order from log time.
        emit(channel_b_, seq++, 1'000'000'000ULL + (11 - i) * 1'000'000ULL);
      }
    }
    // Deliberate collision: two messages on channel A sharing one logTime, with
    // different payloads. Exercises the within-chunk third key element.
    emit(channel_a_, seq++, kCollisionTs);
    emit(channel_a_, seq++, kCollisionTs);

    writer.close();
  }

  // Iterates via the parallel reader, building a fetcher per message. With `invoke_hot`, also invokes each fetcher
  // immediately (hot path) and checks it returns a distinct buffer with equal bytes. The returned fetchers stay valid
  // for cold use after the reader, which lives only for this call, is destroyed.
  std::vector<Item> collect(mcap::MessageByteStore& store, bool invoke_hot) {
    std::vector<Item> items;
    mcap::ConcurrentFileReader source;
    EXPECT_TRUE(source.open(path_).ok());
    mcap::ParallelReader reader;
    EXPECT_TRUE(reader.open(source).ok());

    store.init(path_, reader.chunkIndexes());

    mcap::ParallelReadOptions opts;
    opts.read.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
    opts.maxBytesInFlight = 64ULL * 1024 * 1024;
    opts.threadCount = 2;
    auto on_problem = [](const mcap::Status&) {};

    auto messages = reader.readMessages(on_problem, opts);
    for (auto it = messages.begin(); it != messages.end(); ++it) {
      const auto& mv = *it;
      if (mv.channel == nullptr || mv.message.data == nullptr) {
        continue;
      }
      Item item;
      item.channel_id = mv.channel->id;
      item.log_time = mv.message.logTime;
      item.chunk_start = mv.messageOffset.chunkOffset.value_or(0);
      item.within_chunk = mv.messageOffset.offset;
      const auto* p = reinterpret_cast<const uint8_t*>(mv.message.data);
      item.expected.assign(p, p + mv.message.dataSize);
      item.fetcher = store.makeFetcher(it, mv);
      if (invoke_hot) {
        mcap::ByteView v = item.fetcher();
        EXPECT_EQ(v.size, mv.message.dataSize);
        EXPECT_NE(v.data, mv.message.data) << "hot path returns a message copy, not a chunk alias";
        EXPECT_EQ(0, std::memcmp(v.data, mv.message.data, v.size)) << "hot copy must equal the message bytes";
      }
      items.push_back(std::move(item));
    }
    return items;
  }

  static constexpr mcap::Timestamp kCollisionTs = 9'000'000'000ULL;
  std::string path_;
  mcap::ChannelId channel_a_ = 0;
  mcap::ChannelId channel_b_ = 0;
};

using Order = mcap::ReadMessageOptions::ReadOrder;
using MessageKey = std::tuple<mcap::ChannelId, mcap::Timestamp, uint32_t, mcap::ByteArray, mcap::RecordOffset>;

template <typename View>
std::vector<MessageKey> messageKeys(View&& view) {
  std::vector<MessageKey> keys;
  for (const auto& item : view) {
    const auto& m = item.message;
    keys.emplace_back(
        m.channelId, m.logTime, m.sequence, mcap::ByteArray(m.data, m.data + m.dataSize), item.messageOffset);
  }
  return keys;
}

struct CountingSource : mcap::IReadable {
  mcap::ConcurrentFileReader file;
  std::atomic<uint64_t> reads{0};
  std::atomic<uint64_t> direct{0};
  uint64_t direct_min_size = 0;
  bool short_read = false;
  uint64_t size() const override {
    return file.size();
  }
  bool supportsConcurrentRead() const override {
    return true;
  }
  uint64_t read(std::byte** data, uint64_t offset, uint64_t length) override {
    ++reads;
    return file.read(data, offset, length);
  }
  uint64_t readInto(std::byte* data, uint64_t offset, uint64_t length) override {
    if (length >= direct_min_size) {
      ++direct;
      if (short_read) {
        --length;
      }
    }
    return file.readInto(data, offset, length);
  }
};

TEST_F(MessageByteStoreTest, StaleSummarySizeDoesNotTruncateLaterChunks) {
  writeManyChunkFixture(path_, 5, 3000);
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(path_).ok());
  ASSERT_EQ(reader.chunkIndexes().size(), 5u);
  auto& chunk = const_cast<mcap::ChunkIndex&>(reader.chunkIndexes()[2]);
  --chunk.uncompressedSize;
  auto fail = [](const auto& status) { ADD_FAILURE() << status.message; };
  EXPECT_EQ(messageKeys(reader.readMessages(fail, {})).size(), 5u);
}

TEST_F(MessageByteStoreTest, AdjacentChunksShareReadsAndPreserveSequence) {
  writeManyChunkFixture(path_, 96, 3000);
  CountingSource source;
  ASSERT_TRUE(source.file.open(path_).ok());
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  auto fail = [](const auto& status) { ADD_FAILURE() << status.message; };
  for (auto order : {Order::LogTimeOrder, Order::FileOrder, Order::ReverseLogTimeOrder}) {
    mcap::ParallelReadOptions opts;
    opts.read.readOrder = order;
    opts.maxBytesInFlight = 1024 * 1024;
    source.reads = 0;
    auto keys = messageKeys(reader.readMessages(fail, opts));
    ASSERT_EQ(keys.size(), 96u);
    EXPECT_LT(source.reads.load(), 96u);
    for (size_t i = 0; i < keys.size(); ++i) {
      EXPECT_EQ(std::get<2>(keys[i]), order == Order::ReverseLogTimeOrder ? 95 - i : i);
    }
  }
}

TEST_F(MessageByteStoreTest, FileOrderSkipsUnselectedChunksButRecoveryReadsThem) {
  writeFixture(mcap::Compression::None, false, 256, true);
  CountingSource source;
  ASSERT_TRUE(source.file.open(path_).ok());
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  auto fail = [](const auto& status) { ADD_FAILURE() << status.message; };
  mcap::ReadMessageOptions opts;
  opts.topicFilter = [](auto name) { return name == "/topic/a"; };
  source.reads = 0;
  auto keys = messageKeys(reader.reader().readMessages(fail, opts));
  ASSERT_EQ(keys.size(), 14u);
  const auto filtered = source.reads.load();
  source.reads = 0;
  opts.skipUnselectedChunks = false;
  EXPECT_EQ(messageKeys(reader.reader().readMessages(fail, opts)), keys);
  EXPECT_GT(source.reads.load(), filtered);
}

TEST_F(MessageByteStoreTest, FilterKeepsSchemaFromEarlierUnselectedChunk) {
  mcap::McapWriter writer;
  mcap::McapWriterOptions options("");
  options.noRepeatedSchemas = true;
  ASSERT_TRUE(writer.open(path_, options).ok());
  mcap::Schema schema("test/Raw", "raw", mcap::ByteArray{});
  writer.addSchema(schema);
  for (const auto* topic : {"/a", "/b"}) {
    mcap::Channel channel(topic, "raw", schema.id);
    writer.addChannel(channel);
    mcap::Message message{};
    message.channelId = channel.id;
    message.logTime = channel.id;
    const std::byte value{42};
    message.data = &value;
    message.dataSize = 1;
    ASSERT_TRUE(writer.write(message).ok());
    writer.closeLastChunk();
  }
  writer.close();
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(path_).ok());
  ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::NoFallbackScan).ok());
  ASSERT_TRUE(reader.schemas().empty());
  mcap::ReadMessageOptions opts;
  opts.topicFilter = [](auto name) { return name == "/b"; };
  auto fail = [](const auto& status) { ADD_FAILURE() << status.message; };
  EXPECT_EQ(messageKeys(reader.readMessages(fail, opts)).size(), 1u);
}

TEST_F(MessageByteStoreTest, RawSingleMessageTransfersStorageAndRejectsShortReads) {
  constexpr size_t size = 300000;
  {
    mcap::McapWriter writer;
    mcap::McapWriterOptions options("");
    options.compression = mcap::Compression::None;
    options.chunkSize = 1;
    ASSERT_TRUE(writer.open(path_, options).ok());
    mcap::Channel channel("/raw", "raw", 0);
    writer.addChannel(channel);
    mcap::ByteArray bytes(size, std::byte{42});
    mcap::Message message{};
    message.channelId = channel.id;
    // Put the channel definition in a separate chunk from the sole large message.
    message.data = bytes.data();
    message.dataSize = 1;
    ASSERT_TRUE(writer.write(message).ok());
    message.logTime = 1;
    message.dataSize = bytes.size();
    ASSERT_TRUE(writer.write(message).ok());
    writer.close();
    ASSERT_TRUE(writer.status().ok());
  }
  CountingSource source;
  mcap::ParallelReadOptions opts;
  opts.read.startingAt(1);
  source.direct_min_size = size;
  ASSERT_TRUE(source.file.open(path_).ok());
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  mcap::MessageByteStore store;
  store.init(path_, reader.chunkIndexes());
  mcap::Status problem;
  auto report = [&](const mcap::Status& s) { problem = s; };
  {
    auto view = reader.readMessages(report, opts);
    auto it = view.begin();
    ASSERT_NE(it, view.end());
    auto bytes = store.makeFetcher(it, *it)();
    ASSERT_EQ(bytes.data, it->message.data);
    ASSERT_EQ(bytes.size, size);
    ++it;
    EXPECT_EQ(it, view.end());
    EXPECT_EQ(view.stats().liveDecompressedBytes.load(), 0);
    EXPECT_EQ(bytes.data[size - 1], std::byte{42});
  }
  EXPECT_TRUE(problem.ok());
  EXPECT_EQ(source.direct.load(), 1u);
  source.short_read = true;
  EXPECT_TRUE(messageKeys(reader.readMessages(report, opts)).empty());
  EXPECT_EQ(problem.code, mcap::StatusCode::ReadFailed);
}

TEST_F(MessageByteStoreTest, ParallelOrdersMatchSerialWithOverlappingChunks) {
  for (bool no_index : {false, true}) {
    for (auto codec : {mcap::Compression::None, mcap::Compression::Lz4, mcap::Compression::Zstd}) {
      writeFixture(codec, codec != mcap::Compression::None, 256, true, no_index);
      mcap::ParallelReader reader;
      ASSERT_TRUE(reader.open(path_).ok());
      ASSERT_GT(reader.chunkIndexes().size(), 1u);
      auto fail = [](const mcap::Status& s) { ADD_FAILURE() << s.message; };
      for (auto order : {Order::FileOrder, Order::LogTimeOrder, Order::ReverseLogTimeOrder}) {
        mcap::ParallelReadOptions opts;
        opts.read.readOrder = order;
        opts.threadCount = 2;
        for (bool filtered : {false, true}) {
          if (filtered) {
            opts.read.topicFilter = [](auto topic) { return topic == "/topic/a"; };
            opts.read.startingAt(1'003'000'000).endingBefore(1'008'000'000);
          }
          const auto expected = messageKeys(reader.reader().readMessages(fail, opts.read));
          ASSERT_EQ(expected.size(), filtered ? 5u : 26u);
          EXPECT_EQ(messageKeys(reader.readMessages(fail, opts)), expected);
        }
      }
    }
  }
}

TEST_F(MessageByteStoreTest, DeferredFetchWithoutMessageIndexes) {
  writeFixture(mcap::Compression::Zstd, true, 256, true, true);
  mcap::MessageByteStore store;
  auto items = collect(store, false);
  ASSERT_EQ(items.size(), 26u);
  for (const auto& item : items) {
    const auto bytes = item.fetcher();
    ASSERT_NE(bytes.data, nullptr);
    ASSERT_EQ(bytes.size, item.expected.size());
    EXPECT_EQ(std::memcmp(bytes.data, item.expected.data(), bytes.size), 0);
  }
}

TEST_F(MessageByteStoreTest, BothIndexedReadersRejectZeroLengthWithChannelOffsets) {
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(path_).ok());
  ASSERT_GT(reader.chunkIndexes().size(), 1u);
  // Simulate inconsistent summary metadata after parsing, leaving the data records intact.
  auto& chunk = const_cast<mcap::ChunkIndex&>(reader.chunkIndexes().front());
  ASSERT_FALSE(chunk.messageIndexOffsets.empty());
  chunk.messageIndexLength = 0;
  mcap::ParallelReadOptions opts;
  opts.read.readOrder = Order::LogTimeOrder;
  mcap::Status problem;
  auto report = [&](const mcap::Status& s) { problem = s; };
  EXPECT_TRUE(messageKeys(reader.reader().readMessages(report, opts.read)).empty());
  EXPECT_EQ(problem.code, mcap::StatusCode::InvalidRecord);
  problem = {};
  EXPECT_TRUE(messageKeys(reader.readMessages(report, opts)).empty());
  EXPECT_EQ(problem.code, mcap::StatusCode::InvalidRecord);
}

TEST_F(MessageByteStoreTest, FileOrderReleasesCompletedChunkBeforeSchedulingAnother) {
  writeManyChunkFixture(path_, 16, 3000);
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(path_).ok());
  mcap::ParallelReadOptions opts;
  opts.read.readOrder = Order::FileOrder;
  opts.capPolicy = mcap::MemoryCapPolicy::Strict;
  for (const auto& ci : reader.chunkIndexes()) {
    opts.maxBytesInFlight = std::max(opts.maxBytesInFlight, ci.uncompressedSize);
  }
  auto messages = reader.readMessages([](const auto& s) { ADD_FAILURE() << s.message; }, opts);
  EXPECT_EQ(messageKeys(messages).size(), 16u);
  EXPECT_LE(messages.stats().peakDecompressedBytes.load(), static_cast<int64_t>(opts.maxBytesInFlight));
}

TEST_F(MessageByteStoreTest, FileOrderDoesNotSkipSelectedChunkAfterInflatedIndexLength) {
  writeFixture(mcap::Compression::None, false, 1, true);
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(path_).ok());
  const auto& chunks = reader.chunkIndexes();
  ASSERT_GT(chunks.size(), 13u);
  auto& previous = const_cast<mcap::ChunkIndex&>(chunks[11]);
  previous.messageIndexLength += chunks[12].chunkLength + chunks[12].messageIndexLength;
  mcap::ReadMessageOptions opts;
  opts.readOrder = Order::FileOrder;
  opts.topicFilter = [](auto topic) { return topic == "/topic/b"; };
  EXPECT_EQ(messageKeys(reader.reader().readMessages(opts)).size(), 12u);
}

TEST_F(MessageByteStoreTest, MissingMessageIndexesAndDamagedMiddleChunkStillDeliverLaterMessages) {
  for (auto codec : {mcap::Compression::None, mcap::Compression::Zstd}) {
    writeFixture(codec, true, 256, true, true, true);
    uint64_t start;
    {
      // Windows prohibits opening the fixture for writing while the reader holds it.
      mcap::ParallelReader reader;
      ASSERT_TRUE(reader.open(path_).ok());
      const auto& chunks = reader.chunkIndexes();
      ASSERT_GT(chunks.size(), 3u);
      const auto& middle = chunks[chunks.size() / 2];
      start = middle.chunkStartOffset + middle.chunkLength - middle.compressedSize;
    }
    {
      std::fstream file(path_, std::ios::binary | std::ios::in | std::ios::out);
      ASSERT_TRUE(file.is_open());
      file.seekp(static_cast<std::streamoff>(start));
      file.put(static_cast<char>(mcap::OpCode::Header));
      file.close();
      ASSERT_TRUE(file.good());
    }
    mcap::ParallelReader reader;
    ASSERT_TRUE(reader.open(path_).ok());
    const auto& chunks = reader.chunkIndexes();
    ASSERT_GT(chunks.size(), 3u);
    mcap::ParallelReadOptions opts;
    opts.read.readOrder = Order::LogTimeOrder;
    int errors = 0;
    auto report = [&](const mcap::Status&) { ++errors; };
    const auto keys = messageKeys(reader.readMessages(report, opts));
    EXPECT_EQ(errors, 1);
    EXPECT_EQ(keys, messageKeys(reader.reader().readMessages(report, opts.read)));
    EXPECT_EQ(errors, 2);
    EXPECT_TRUE(std::any_of(keys.begin(), keys.end(), [&](const auto& key) {
      return std::get<4>(key).chunkOffset == chunks.back().chunkStartOffset;
    }));
    const auto last_offset = chunks.back().chunkStartOffset;
    ASSERT_TRUE(reader.reader().readSummary(mcap::ReadSummaryMethod::ForceScan, report).ok());
    EXPECT_GT(errors, 2);
    ASSERT_FALSE(reader.chunkIndexes().empty());
    EXPECT_EQ(reader.chunkIndexes().back().chunkStartOffset, last_offset);
  }
}

TEST_F(MessageByteStoreTest, BadMiddleChunkDoesNotHideLaterMessages) {
  writeManyChunkFixture(path_, 5, 3000);
  uint64_t offset;
  {
    mcap::ParallelReader reader;
    ASSERT_TRUE(reader.open(path_).ok());
    ASSERT_EQ(reader.chunkIndexes().size(), 5u);
    offset = reader.chunkIndexes()[2].chunkStartOffset + 9 + 24;  // uncompressed CRC
  }
  {
    std::fstream file(path_, std::ios::binary | std::ios::in | std::ios::out);
    file.seekg(static_cast<std::streamoff>(offset));
    const int byte = file.get();
    ASSERT_NE(byte, EOF);
    file.seekp(static_cast<std::streamoff>(offset));
    file.put(static_cast<char>(byte ^ 1));
    ASSERT_TRUE(file.good());
  }
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(path_).ok());
  mcap::ParallelReadOptions opts;
  opts.read.readOrder = Order::LogTimeOrder;
  int errors = 0;
  auto report = [&](const mcap::Status& s) {
    EXPECT_EQ(s.code, mcap::StatusCode::InvalidCrc);
    ++errors;
  };
  auto view = reader.readMessages(report, opts);
  const auto keys = messageKeys(view);
  ASSERT_EQ(keys.size(), 4u);
  EXPECT_EQ(std::get<2>(keys.back()), 4u);
  EXPECT_EQ(errors, 1);
  EXPECT_EQ(view.status().code, mcap::StatusCode::InvalidCrc);
  EXPECT_EQ(messageKeys(reader.reader().readMessages(report, opts.read)), keys);
  EXPECT_EQ(errors, 2);
  opts.read.readOrder = Order::FileOrder;
  EXPECT_EQ(messageKeys(reader.reader().readMessages(report, opts.read)), keys);
  EXPECT_EQ(errors, 3);
  ASSERT_TRUE(reader.reader().readSummary(mcap::ReadSummaryMethod::ForceScan, report).ok());
  EXPECT_EQ(errors, 4);
  EXPECT_EQ(reader.reader().statistics()->messageCount, 4u);
}

TEST_F(MessageByteStoreTest, RejectsDamagedChunkOnIndexedScanAndColdReads) {
  for (auto codec : {mcap::Compression::None, mcap::Compression::Lz4, mcap::Compression::Zstd}) {
    writeFixture(codec, codec != mcap::Compression::None, 1024 * 1024);
    mcap::MessageByteStore store;
    auto items = collect(store, false);
    ASSERT_EQ(items.size(), 26u);
    {
      // Flip a payload bit for raw records, or damage the stored CRC independently of the codec.
      const auto offset = items.front().chunk_start +
                          (codec == mcap::Compression::None ? 9 + 40 + items.front().within_chunk + 9 + 22 : 9 + 24);
      std::fstream file(path_, std::ios::binary | std::ios::in | std::ios::out);
      file.seekg(static_cast<std::streamoff>(offset));
      const int byte = file.get();
      ASSERT_NE(byte, EOF);
      file.seekp(static_cast<std::streamoff>(offset));
      file.put(static_cast<char>(byte ^ 1));
      ASSERT_TRUE(file.good());
    }
    EXPECT_EQ(items.front().fetcher().data, nullptr);
    mcap::ParallelReader reader;
    ASSERT_TRUE(reader.open(path_).ok());
    mcap::Status problem;
    auto report = [&](const mcap::Status& s) { problem = s; };
    mcap::ParallelReadOptions opts;
    for (auto order : {Order::FileOrder, Order::LogTimeOrder}) {
      opts.read.readOrder = order;
      problem = {};
      EXPECT_TRUE(messageKeys(reader.reader().readMessages(report, opts.read)).empty());
      EXPECT_EQ(problem.code, mcap::StatusCode::InvalidCrc);
      problem = {};
      EXPECT_TRUE(messageKeys(reader.readMessages(report, opts)).empty());
      EXPECT_EQ(problem.code, mcap::StatusCode::InvalidCrc);
    }
  }
}

TEST_F(MessageByteStoreTest, HotPathReturnsMessageCopy) {
  mcap::MessageByteStore store;
  auto items = collect(store, /*invoke_hot=*/true);
  ASSERT_GE(items.size(), 24u);
}

TEST(UnchunkedPayloadStoreTest, FetchesRetainedPayloadAfterReaderCloses) {
  static std::atomic<int> counter{0};
  const std::string path = (std::filesystem::temp_directory_path() /
                            ("pj_unchunked_payload_" + std::to_string(counter.fetch_add(1)) + ".mcap"))
                               .string();
  struct Cleanup {
    std::string path;
    ~Cleanup() {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    }
  } cleanup{path};

  const std::vector<uint8_t> expected = {'i', 'n', 'd', 'e', 'x', 'l', 'e', 's', 's'};
  mcap::ChannelId channelId = 0;
  constexpr mcap::Timestamp kLogTime = 42'000;
  {
    mcap::McapWriter writer;
    mcap::McapWriterOptions options("");
    options.noChunking = true;
    ASSERT_TRUE(writer.open(path, options).ok());
    mcap::Schema schema("test/Raw", "raw", mcap::ByteArray{});
    writer.addSchema(schema);
    mcap::Channel channel("/topic/raw", "raw", schema.id);
    writer.addChannel(channel);
    channelId = channel.id;

    mcap::Message message;
    message.channelId = channel.id;
    message.logTime = kLogTime;
    message.publishTime = kLogTime;
    message.dataSize = expected.size();
    message.data = reinterpret_cast<const std::byte*>(expected.data());
    ASSERT_TRUE(writer.write(message).ok());
    writer.close();
  }

  uint64_t recordOffset = 0;
  uint64_t payloadSize = 0;
  {
    mcap::McapReader reader;
    ASSERT_TRUE(reader.open(path).ok());
    ASSERT_TRUE(reader.readSummary(mcap::ReadSummaryMethod::AllowFallbackScan).ok());
    EXPECT_TRUE(reader.chunkIndexes().empty());

    mcap::ReadMessageOptions options;
    options.readOrder = mcap::ReadMessageOptions::ReadOrder::FileOrder;
    auto onProblem = [](const mcap::Status&) {};
    auto messages = reader.readMessages(onProblem, options);
    auto it = messages.begin();
    ASSERT_NE(it, messages.end());
    ASSERT_FALSE(it->messageOffset.chunkOffset.has_value());
    recordOffset = it->messageOffset.offset;
    payloadSize = it->message.dataSize;
  }

  mcap::ByteView retained;
  {
    mcap::UnchunkedPayloadStore store(path);
    retained = store.fetch(recordOffset, payloadSize, channelId, kLogTime);
    ASSERT_EQ(retained.size, expected.size());
    EXPECT_EQ(0, std::memcmp(retained.data, expected.data(), retained.size));

    const auto mismatch = store.fetch(recordOffset, payloadSize, channelId, kLogTime + 1);
    EXPECT_EQ(mismatch.size, 0u);
  }

  ASSERT_EQ(retained.size, expected.size());
  EXPECT_EQ(0, std::memcmp(retained.data, expected.data(), retained.size))
      << "the returned payload must own its bytes independently of the store";
}

TEST(ParallelReaderTest, ChunkedSummaryWithoutChunkIndexesExposesChunkOffsets) {
  static std::atomic<int> counter{0};
  const std::string path = (std::filesystem::temp_directory_path() /
                            ("pj_chunked_without_indexes_" + std::to_string(counter.fetch_add(1)) + ".mcap"))
                               .string();
  struct Cleanup {
    std::string path;
    ~Cleanup() {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    }
  } cleanup{path};

  const std::vector<uint8_t> payload = {'c', 'h', 'u', 'n', 'k', 'e', 'd'};
  {
    mcap::McapWriter writer;
    mcap::McapWriterOptions options("");
    options.noChunkIndex = true;
    options.compression = mcap::Compression::None;
    options.chunkSize = 1;
    ASSERT_TRUE(writer.open(path, options).ok());
    mcap::Schema schema("test/Raw", "raw", mcap::ByteArray{});
    writer.addSchema(schema);
    mcap::Channel channel("/topic/raw", "raw", schema.id);
    writer.addChannel(channel);

    mcap::Message message;
    message.channelId = channel.id;
    message.logTime = 42'000;
    message.publishTime = message.logTime;
    message.dataSize = payload.size();
    message.data = reinterpret_cast<const std::byte*>(payload.data());
    ASSERT_TRUE(writer.write(message).ok());
    writer.close();
  }

  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(path).ok());
  ASSERT_TRUE(reader.chunkIndexes().empty()) << "a valid Statistics-only summary must not force an AllowFallbackScan";

  mcap::ReadMessageOptions options;
  options.readOrder = mcap::ReadMessageOptions::ReadOrder::FileOrder;
  auto messages = reader.reader().readMessages([](const mcap::Status&) {}, options);
  auto it = messages.begin();
  ASSERT_NE(it, messages.end());
  EXPECT_TRUE(it->messageOffset.chunkOffset.has_value())
      << "the indexless source path must eagerly copy payloads owned by a decompressed chunk";
}

// An uncompressed chunk whose record declares a larger uncompressedSize than the bytes it carries must be rejected:
// copying uncompressedSize bytes from `records` reads past the record into the heap. Every chunk reader parses the
// record through McapReader::ParseChunk, so the parallel reader and the upstream indexed reader must both refuse it.
class OversizedUncompressedChunkTest : public ::testing::Test {
 protected:
  void SetUp() override {
    static std::atomic<int> counter{0};
    path_ = (std::filesystem::temp_directory_path() /
             ("pj_oversized_uncompressed_chunk_" + std::to_string(counter.fetch_add(1)) + ".mcap"))
                .string();
    {
      mcap::McapWriter writer;
      mcap::McapWriterOptions options("");
      options.compression = mcap::Compression::None;
      ASSERT_TRUE(writer.open(path_, options).ok());
      mcap::Schema schema("test/Raw", "raw", mcap::ByteArray{});
      writer.addSchema(schema);
      mcap::Channel channel("/topic/raw", "raw", schema.id);
      writer.addChannel(channel);
      const std::vector<uint8_t> payload = {'p', 'a', 'y', 'l', 'o', 'a', 'd'};
      for (uint64_t i = 0; i < 3; ++i) {
        mcap::Message message;
        message.channelId = channel.id;
        message.sequence = static_cast<uint32_t>(i);
        message.logTime = (i + 1) * 1'000;
        message.publishTime = message.logTime;
        message.dataSize = payload.size();
        message.data = reinterpret_cast<const std::byte*>(payload.data());
        ASSERT_TRUE(writer.write(message).ok());
      }
      writer.close();
    }

    // Walk the data section to the first Chunk record and grow its uncompressed_size (opcode u8, length u64,
    // message_start_time u64, message_end_time u64, uncompressed_size u64). The summary's ChunkIndex keeps the
    // true size, as a crafted file would.
    std::fstream file(path_, std::ios::in | std::ios::out | std::ios::binary);
    ASSERT_TRUE(file);
    uint64_t offset = 8;  // magic
    for (;;) {
      file.seekg(static_cast<std::streamoff>(offset));
      uint8_t opcode = 0;
      uint64_t length = 0;
      file.read(reinterpret_cast<char*>(&opcode), 1);
      file.read(reinterpret_cast<char*>(&length), 8);
      ASSERT_TRUE(file) << "no Chunk record in the fixture";
      if (opcode == static_cast<uint8_t>(mcap::OpCode::Chunk)) {
        const auto field = static_cast<std::streamoff>(offset + 1 + 8 + 8 + 8);
        uint64_t uncompressed = 0;
        file.seekg(field);
        file.read(reinterpret_cast<char*>(&uncompressed), 8);
        uncompressed += 64 * 1024;
        file.seekp(field);
        file.write(reinterpret_cast<const char*>(&uncompressed), 8);
        ASSERT_TRUE(file);
        break;
      }
      offset += 1 + 8 + length;
    }
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }

  std::string path_;
};

TEST_F(OversizedUncompressedChunkTest, ParallelReaderRejectsTheChunk) {
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(path_).ok());
  std::vector<mcap::Status> problems;
  size_t messages = 0;
  for (const auto& view : reader.readMessages([&](const mcap::Status& s) { problems.push_back(s); }, {})) {
    (void)view;
    ++messages;
  }
  EXPECT_EQ(messages, 0u);
  ASSERT_FALSE(problems.empty());
  EXPECT_EQ(problems.front().code, mcap::StatusCode::DecompressionSizeMismatch) << problems.front().message;
}

TEST_F(OversizedUncompressedChunkTest, IndexedReaderRejectsTheChunk) {
  mcap::McapReader reader;
  ASSERT_TRUE(reader.open(path_).ok());
  std::vector<mcap::Status> problems;
  size_t messages = 0;
  mcap::ReadMessageOptions options;
  options.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
  for (const auto& view : reader.readMessages([&](const mcap::Status& s) { problems.push_back(s); }, options)) {
    (void)view;
    ++messages;
  }
  reader.close();
  EXPECT_EQ(messages, 0u);
  ASSERT_FALSE(problems.empty());
  EXPECT_EQ(problems.front().code, mcap::StatusCode::DecompressionSizeMismatch) << problems.front().message;
}

// A retained hot ByteView must NOT keep its source chunk resident. One MCAP chunk backs ~100 messages, so if the hot
// anchor pinned the chunk, a per-message object topic present in every chunk (e.g. /tf) would pin the whole
// decompressed file. The first message's hot view is held to the end of iteration; its source chunk must have been
// freed (weak handle expired) while the copied bytes stay valid.
TEST_F(MessageByteStoreTest, HotViewDoesNotPinSourceChunk) {
  mcap::MessageByteStore store;
  mcap::ConcurrentFileReader source;
  ASSERT_TRUE(source.open(path_).ok());
  mcap::ParallelReader reader;
  ASSERT_TRUE(reader.open(source).ok());
  store.init(path_, reader.chunkIndexes());

  mcap::ParallelReadOptions opts;
  opts.read.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
  opts.maxBytesInFlight = 64ULL * 1024 * 1024;
  opts.threadCount = 2;
  auto on_problem = [](const mcap::Status&) {};

  auto messages = reader.readMessages(on_problem, opts);
  auto it = messages.begin();
  ASSERT_NE(it, messages.end());
  ASSERT_NE(it->message.data, nullptr);

  // First message: capture its chunk liveness handle + a retained hot view.
  std::weak_ptr<const void> first_chunk = it.currentBuffer();
  ASSERT_FALSE(first_chunk.expired()) << "the first message's chunk is live during iteration";
  const auto* p = reinterpret_cast<const uint8_t*>(it->message.data);
  std::vector<uint8_t> expected(p, p + it->message.dataSize);
  mcap::ByteView held = store.makeFetcher(it, *it)();  // hot: a copy of the first message
  ASSERT_NE(held.data, nullptr);

  // Drive iteration to the end so the reader advances past — and frees — the
  // first chunk, while we keep `held` alive throughout.
  size_t count = 1;
  for (++it; it != messages.end(); ++it) {
    ++count;
  }
  ASSERT_GE(count, 24u) << "fixture must span multiple chunks";

  EXPECT_TRUE(first_chunk.expired())
      << "a retained hot view must not pin its source chunk (the chunk-pinning memory bug)";
  ASSERT_EQ(held.size, expected.size());
  EXPECT_EQ(0, std::memcmp(held.data, expected.data(), held.size)) << "the copy outlives its source chunk";
}

// Scaled guard for the chunk-pinning invariant: retaining EVERY message's bytes (as the host does for object topics)
// must not grow resident decompressed memory toward the whole file. If each retained hot view pinned its chunk, peak
// residency would equal the entire decompressed dataset; it must track the in-flight byte budget. Asserts on the
// reader's own peak-residency stat and that no retained view keeps a chunk alive.
TEST_F(MessageByteStoreTest, RetainingEveryMessageKeepsResidencyBounded) {
  const std::string big = path_ + ".big";
  writeManyChunkFixture(big, /*count=*/200, /*payload_bytes=*/4096);
  struct Cleanup {
    std::string p;
    ~Cleanup() {
      std::error_code ec;
      std::filesystem::remove(p, ec);
    }
  } cleanup{big};

  constexpr uint64_t kBudget = 64ULL * 1024;  // whole decompressed file is ~800 KB
  mcap::MessageByteStore store;
  std::vector<mcap::ByteView> held;  // simulate the host retaining object payloads
  std::vector<std::weak_ptr<const void>> chunks;
  std::vector<uint8_t> first_expected;
  int64_t peak = 0;
  size_t total_payload = 0;
  {
    mcap::ConcurrentFileReader source;
    ASSERT_TRUE(source.open(big).ok());
    mcap::ParallelReader reader;
    ASSERT_TRUE(reader.open(source).ok());
    store.init(big, reader.chunkIndexes());
    mcap::ParallelReadOptions opts;
    opts.read.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
    opts.maxBytesInFlight = kBudget;
    opts.threadCount = 2;
    auto messages = reader.readMessages([](const mcap::Status&) {}, opts);
    for (auto it = messages.begin(); it != messages.end(); ++it) {
      if (it->message.data == nullptr) {
        continue;
      }
      if (held.empty()) {
        const auto* p = reinterpret_cast<const uint8_t*>(it->message.data);
        first_expected.assign(p, p + it->message.dataSize);
      }
      chunks.push_back(it.currentBuffer());
      mcap::ByteView v = store.makeFetcher(it, *it)();  // retained for the whole run
      ASSERT_NE(v.data, nullptr);
      total_payload += v.size;
      held.push_back(std::move(v));
    }
    peak = messages.stats().peakDecompressedBytes.load();
  }
  ASSERT_GE(held.size(), 200u);
  EXPECT_GT(total_payload, 4u * kBudget) << "fixture too small to discriminate";

  // Peak resident decompressed bytes tracked the budget, not the whole file.
  EXPECT_LE(peak, static_cast<int64_t>(kBudget) + 64 * 1024)
      << "retaining every message held " << peak << " B resident (budget " << kBudget << " B)";
  // No retained view kept its source chunk alive.
  size_t pinned = 0;
  for (const auto& w : chunks) {
    if (!w.expired()) {
      ++pinned;
    }
  }
  EXPECT_EQ(pinned, 0u) << pinned << " chunk(s) still pinned by retained hot views";
  // The retained payloads are still the right bytes after their chunks are gone.
  ASSERT_EQ(held.front().size, first_expected.size());
  EXPECT_EQ(0, std::memcmp(held.front().data, first_expected.data(), held.front().size));
}

TEST_F(MessageByteStoreTest, ColdPathReproducesEveryMessage) {
  mcap::MessageByteStore store;
  std::vector<Item> items = collect(store, /*invoke_hot=*/false);
  ASSERT_GE(items.size(), 24u);

  // Reader + source are destroyed (collect() returned): all fetches go cold.
  size_t collisions = 0;
  for (const auto& item : items) {
    if (item.log_time == kCollisionTs) {
      ++collisions;
    }
    mcap::ByteView v = item.fetcher();
    ASSERT_NE(v.data, nullptr) << "cold fetch returned empty";
    ASSERT_EQ(v.size, item.expected.size());
    EXPECT_EQ(0, std::memcmp(v.data, item.expected.data(), v.size));
  }
  EXPECT_EQ(collisions, 2u) << "fixture must exercise duplicate (channel, logTime)";
}

// The cold path decompresses each chunk itself, so every compression a chunk can carry must round-trip.
TEST_F(MessageByteStoreTest, ColdPathReproducesEveryMessageForEachCompression) {
  for (const auto compression : {mcap::Compression::None, mcap::Compression::Lz4, mcap::Compression::Zstd}) {
    SCOPED_TRACE(static_cast<int>(compression));
    writeFixture(compression, /*force=*/true);
    mcap::MessageByteStore store;
    std::vector<Item> items = collect(store, /*invoke_hot=*/false);
    ASSERT_GE(items.size(), 26u);
    for (const auto& item : items) {
      mcap::ByteView v = item.fetcher();
      ASSERT_NE(v.data, nullptr) << "cold fetch returned empty";
      ASSERT_EQ(v.size, item.expected.size());
      EXPECT_EQ(0, std::memcmp(v.data, item.expected.data(), v.size));
    }
  }
}

// Messages sharing (channel, logTime) in ONE chunk differ only by their record offset.
TEST_F(MessageByteStoreTest, ColdDuplicateChannelAndLogTimeInOneChunk) {
  writeFixture(mcap::Compression::Zstd, /*force=*/true, /*chunk_size=*/1024 * 1024);  // one chunk
  mcap::MessageByteStore store;
  std::vector<Item> items = collect(store, /*invoke_hot=*/false);
  std::vector<const Item*> dups;
  for (const auto& item : items) {
    if (item.log_time == kCollisionTs) {
      dups.push_back(&item);
    }
  }
  ASSERT_EQ(dups.size(), 2u);
  ASSERT_EQ(dups[0]->channel_id, dups[1]->channel_id);
  ASSERT_EQ(dups[0]->chunk_start, dups[1]->chunk_start) << "fixture must put both in one chunk";
  ASSERT_NE(dups[0]->within_chunk, dups[1]->within_chunk);
  ASSERT_NE(dups[0]->expected, dups[1]->expected);
  for (const Item* item : dups) {
    mcap::ByteView v = item->fetcher();
    ASSERT_NE(v.data, nullptr);
    ASSERT_EQ(v.size, item->expected.size());
    EXPECT_EQ(0, std::memcmp(v.data, item->expected.data(), v.size));
  }
}

// The within-chunk offset comes from the file's message index, so it is untrusted: an offset that does not land on
// the fetcher's own Message record must fail closed, never read past the decompressed chunk.
TEST_F(MessageByteStoreTest, ColdFetchAtWrongOffsetFailsClosed) {
  writeFixture(mcap::Compression::Lz4, /*force=*/true, /*chunk_size=*/1024 * 1024);  // one chunk
  mcap::MessageByteStore store;
  std::vector<Item> items = collect(store, /*invoke_hot=*/false);
  ASSERT_GE(items.size(), 2u);

  mcap::detail::ColdChunkStore cold;
  cold.filepath_ = path_;
  cold.capacity_bytes_ = 64ULL * 1024 * 1024;
  {
    mcap::ParallelReader reader;
    ASSERT_TRUE(reader.open(path_).ok());
    ASSERT_EQ(reader.chunkIndexes().size(), 1u);
    for (const auto& ci : reader.chunkIndexes()) {
      cold.meta_[ci.chunkStartOffset] = mcap::detail::ColdChunkStore::ChunkMeta{.length = ci.chunkLength};
    }
  }
  const Item& a = items[0];
  const Item& b = items[1];
  ASSERT_EQ(a.chunk_start, b.chunk_start);
  ASSERT_TRUE(a.channel_id != b.channel_id || a.log_time != b.log_time);

  // Sanity: the right offset resolves.
  ASSERT_EQ(cold.fetch(a.chunk_start, a.within_chunk, a.channel_id, a.log_time).size, a.expected.size());

  const mcap::ByteOffset bad_offsets[] = {
      a.within_chunk + 1,
      a.within_chunk + 3,
      a.within_chunk + 9,  // inside the Message header
      b.within_chunk,      // a valid Message record, but someone else's
      uint64_t{1} << 40,   // far past the chunk end
      std::numeric_limits<mcap::ByteOffset>::max() - 4,
  };
  for (const auto offset : bad_offsets) {
    SCOPED_TRACE(offset);
    mcap::ByteView v = cold.fetch(a.chunk_start, offset, a.channel_id, a.log_time);
    EXPECT_EQ(v.data, nullptr);
    EXPECT_EQ(v.size, 0u);
  }
  // The store is still usable after the failures.
  mcap::ByteView ok = cold.fetch(b.chunk_start, b.within_chunk, b.channel_id, b.log_time);
  ASSERT_EQ(ok.size, b.expected.size());
  EXPECT_EQ(0, std::memcmp(ok.data, b.expected.data(), ok.size));
}

TEST_F(MessageByteStoreTest, ColdReturnsIndependentMessageSizedCopies) {
  mcap::MessageByteStore store;
  std::vector<Item> items = collect(store, /*invoke_hot=*/false);
  ASSERT_FALSE(items.empty());

  // Two cold reads of the SAME message must yield distinct buffers: a
  // chunk-anchored span would return the same pointer both times.
  mcap::ByteView a = items.front().fetcher();
  mcap::ByteView b = items.front().fetcher();
  ASSERT_NE(a.data, nullptr);
  ASSERT_NE(b.data, nullptr);
  EXPECT_NE(a.data, b.data) << "cold path must return a per-message copy";
  ASSERT_EQ(a.size, b.size);
  EXPECT_EQ(0, std::memcmp(a.data, b.data, a.size));
}

TEST_F(MessageByteStoreTest, TinyCacheStaysCorrectUnderEviction) {
  mcap::MessageByteStore store;
  std::vector<Item> items;
  {
    mcap::ConcurrentFileReader source;
    ASSERT_TRUE(source.open(path_).ok());
    mcap::ParallelReader reader;
    ASSERT_TRUE(reader.open(source).ok());
    // 1-byte budget: every cold miss evicts the previous chunk immediately.
    store.init(path_, reader.chunkIndexes(), {.cacheCapacityBytes = 1});
    mcap::ParallelReadOptions opts;
    opts.read.readOrder = mcap::ReadMessageOptions::ReadOrder::LogTimeOrder;
    auto on_problem = [](const mcap::Status&) {};
    auto messages = reader.readMessages(on_problem, opts);
    for (auto it = messages.begin(); it != messages.end(); ++it) {
      const auto& mv = *it;
      if (mv.channel == nullptr || mv.message.data == nullptr) {
        continue;
      }
      Item item;
      const auto* p = reinterpret_cast<const uint8_t*>(mv.message.data);
      item.expected.assign(p, p + mv.message.dataSize);
      item.fetcher = store.makeFetcher(it, mv);
      items.push_back(std::move(item));
    }
  }
  for (const auto& item : items) {
    mcap::ByteView v = item.fetcher();
    ASSERT_NE(v.data, nullptr);
    ASSERT_EQ(v.size, item.expected.size());
    EXPECT_EQ(0, std::memcmp(v.data, item.expected.data(), v.size));
  }
}

TEST_F(MessageByteStoreTest, RemovedFileFailsClosedNoRetryStorm) {
  mcap::MessageByteStore store;
  std::vector<Item> items = collect(store, /*invoke_hot=*/false);
  ASSERT_FALSE(items.empty());

  // Delete the file before any cold open happens (open is lazy on first miss).
  std::error_code ec;
  std::filesystem::remove(path_, ec);
  ASSERT_FALSE(ec);

  mcap::ByteView v1 = items.front().fetcher();
  EXPECT_EQ(v1.data, nullptr);
  // Latched failure: a second call must also fail fast (and not crash).
  mcap::ByteView v2 = items.front().fetcher();
  EXPECT_EQ(v2.data, nullptr);
}

// A chunk that cannot be loaded is read once: later fetches fail without touching the file, even after the file is
// good again. Re-reading it on every fetch would hold the cold lock for a whole chunk read per message.
TEST_F(MessageByteStoreTest, UnreadableChunkIsNotReadAgain) {
  writeFixture(mcap::Compression::Lz4, /*force=*/true, /*chunk_size=*/1024 * 1024);  // one chunk
  mcap::MessageByteStore store;
  std::vector<Item> items = collect(store, /*invoke_hot=*/false);
  ASSERT_GE(items.size(), 2u);

  uint64_t chunk_start = 0;
  {
    mcap::ParallelReader reader;
    ASSERT_TRUE(reader.open(path_).ok());
    ASSERT_EQ(reader.chunkIndexes().size(), 1u);
    chunk_start = reader.chunkIndexes().front().chunkStartOffset;
  }
  const auto write_opcode = [&](char opcode) {
    std::fstream file(path_, std::ios::in | std::ios::out | std::ios::binary);
    ASSERT_TRUE(file.is_open());
    file.seekp(static_cast<std::streamoff>(chunk_start));
    file.write(&opcode, 1);
    ASSERT_TRUE(file.good());
  };
  char original = 0;
  {
    std::ifstream file(path_, std::ios::binary);
    file.seekg(static_cast<std::streamoff>(chunk_start));
    file.read(&original, 1);
    ASSERT_TRUE(file.good());
  }

  write_opcode(0x00);  // no longer a Chunk record
  EXPECT_EQ(items.front().fetcher().data, nullptr);
  write_opcode(original);
  EXPECT_EQ(items.front().fetcher().data, nullptr) << "the failed chunk was read again";
  EXPECT_EQ(items.back().fetcher().data, nullptr) << "another message of the failed chunk read it again";
}

TEST_F(MessageByteStoreTest, FetcherSurvivesStoreDestroyed) {
  auto store = std::make_unique<mcap::MessageByteStore>();
  std::vector<Item> items = collect(*store, /*invoke_hot=*/false);
  ASSERT_FALSE(items.empty());
  mcap::MessageByteFetcher fetcher = items.front().fetcher;
  std::vector<uint8_t> expected = items.front().expected;

  // Store alive -> cold path works.
  mcap::ByteView before = fetcher();
  ASSERT_NE(before.data, nullptr);
  ASSERT_EQ(before.size, expected.size());
  EXPECT_EQ(0, std::memcmp(before.data, expected.data(), before.size));

  // The host destroys the source plugin handle after import, but ObjectStore lazy closures can be pulled later: the
  // fetcher must keep the cold state alive.
  store.reset();
  mcap::ByteView after = fetcher();
  ASSERT_NE(after.data, nullptr) << "fetcher must survive source teardown";
  ASSERT_EQ(after.size, expected.size());
  EXPECT_EQ(0, std::memcmp(after.data, expected.data(), after.size));
}

TEST_F(MessageByteStoreTest, ConcurrentColdReads) {
  mcap::MessageByteStore store;
  std::vector<Item> items = collect(store, /*invoke_hot=*/false);
  ASSERT_GE(items.size(), 24u);

  std::atomic<int> mismatches{0};
  auto worker = [&items, &mismatches](size_t begin, size_t step) {
    for (size_t i = begin; i < items.size(); i += step) {
      mcap::ByteView v = items[i].fetcher();
      if (v.data == nullptr || v.size != items[i].expected.size() ||
          std::memcmp(v.data, items[i].expected.data(), v.size) != 0) {
        mismatches.fetch_add(1);
      }
    }
  };
  std::thread t0(worker, 0, 2);
  std::thread t1(worker, 1, 2);
  t0.join();
  t1.join();
  EXPECT_EQ(mismatches.load(), 0);
}

TEST(MessageByteStoreInit, NonReadablePathReportsOnce) {
  int count = 0;
  mcap::MessageByteStore store;
  store.init("/definitely/does/not/exist/pj_mbs_missing.mcap", {}, {}, [&count](const mcap::Status&) { ++count; });
  EXPECT_EQ(count, 1);
}

// A compressed chunk whose record declares an enormous uncompressed_size must be rejected before any reader allocates
// it: lz4 and zstd readers size their output buffer from that field. The summary's ChunkIndex keeps the true size, as a
// crafted file would, so the parallel reader's index-based cap alone does not catch it, and the serial file-order scan
// (the plugin's retry path) has no index to check against.
struct RemoveOnExit {
  std::string path;
  ~RemoveOnExit() {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
};

std::string writeChunkWithHugeDeclaredSize(mcap::Compression compression, const std::string& tag) {
  const std::string path =
      (std::filesystem::temp_directory_path() / ("pj_huge_chunk_" + tag + "_" + std::to_string(::getpid()) + ".mcap"))
          .string();
  {
    mcap::McapWriter writer;
    mcap::McapWriterOptions options("");
    options.compression = compression;
    options.forceCompression = true;  // the writer stores chunks under 1 KiB uncompressed
    EXPECT_TRUE(writer.open(path, options).ok());
    mcap::Schema schema("test/Raw", "raw", mcap::ByteArray{});
    writer.addSchema(schema);
    mcap::Channel channel("/topic/raw", "raw", schema.id);
    writer.addChannel(channel);
    const std::vector<uint8_t> payload = makePayload(1, 1);
    for (uint64_t i = 0; i < 3; ++i) {
      mcap::Message message;
      message.channelId = channel.id;
      message.sequence = static_cast<uint32_t>(i);
      message.logTime = (i + 1) * 1'000;
      message.publishTime = message.logTime;
      message.dataSize = payload.size();
      message.data = reinterpret_cast<const std::byte*>(payload.data());
      EXPECT_TRUE(writer.write(message).ok());
    }
    writer.close();
  }
  // Chunk record: opcode u8, length u64, message_start_time u64, message_end_time u64, uncompressed_size u64.
  std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
  uint64_t offset = 8;  // magic
  for (;;) {
    file.seekg(static_cast<std::streamoff>(offset));
    uint8_t opcode = 0;
    uint64_t length = 0;
    file.read(reinterpret_cast<char*>(&opcode), 1);
    file.read(reinterpret_cast<char*>(&length), 8);
    if (!file) {
      ADD_FAILURE() << "no Chunk record in the fixture";
      return path;
    }
    if (opcode == static_cast<uint8_t>(mcap::OpCode::Chunk)) {
      const uint64_t huge = uint64_t{1} << 46;  // 64 TiB: no allocator can satisfy it
      file.seekp(static_cast<std::streamoff>(offset + 1 + 8 + 8 + 8));
      file.write(reinterpret_cast<const char*>(&huge), 8);
      EXPECT_TRUE(file);
      return path;
    }
    offset += 1 + 8 + length;
  }
}

TEST(HugeDeclaredChunkSize, ParallelReaderRejectsAZstdChunk) {
  const std::string path = writeChunkWithHugeDeclaredSize(mcap::Compression::Zstd, "zstd");
  const RemoveOnExit cleanup{path};
  size_t messages = 0;
  std::vector<mcap::Status> problems;
  {
    mcap::ParallelReader reader;
    ASSERT_TRUE(reader.open(path).ok());
    for (const auto& view : reader.readMessages([&](const mcap::Status& s) { problems.push_back(s); }, {})) {
      (void)view;
      ++messages;
    }
  }
  EXPECT_EQ(messages, 0u);
  ASSERT_FALSE(problems.empty());
  EXPECT_EQ(problems.front().code, mcap::StatusCode::InvalidRecord) << problems.front().message;
}

TEST(HugeDeclaredChunkSize, SerialFileOrderScanRejectsAnLz4Chunk) {
  const std::string path = writeChunkWithHugeDeclaredSize(mcap::Compression::Lz4, "lz4");
  const RemoveOnExit cleanup{path};
  size_t messages = 0;
  std::vector<mcap::Status> problems;
  {
    mcap::McapReader reader;
    ASSERT_TRUE(reader.open(path).ok());
    mcap::ReadMessageOptions options;
    options.readOrder = mcap::ReadMessageOptions::ReadOrder::FileOrder;
    for (const auto& view : reader.readMessages([&](const mcap::Status& s) { problems.push_back(s); }, options)) {
      (void)view;
      ++messages;
    }
    reader.close();
  }

  EXPECT_EQ(messages, 0u);
  ASSERT_FALSE(problems.empty());
  EXPECT_EQ(problems.front().code, mcap::StatusCode::InvalidRecord) << problems.front().message;
}

}  // namespace
