// SPDX-License-Identifier: MIT
#include "rrd_file.hpp"

#include <arrow/io/memory.h>
#include <arrow/ipc/reader.h>
#include <arrow/util/compression.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>
#include <pj_utf8_path/utf8_path.hpp>

namespace pj_rerun {
namespace {

constexpr uint64_t kStreamHeaderSize = 12;
constexpr uint64_t kMessageHeaderSize = 16;
constexpr uint64_t kStreamFooterSize = 32;
constexpr uint64_t kFooterMagicOffset = 20;  // after one {u64 offset, u64 size, u32 crc} entry
constexpr uint8_t kSerializerProtobuf = 2;
constexpr uint64_t kMaxLz4Ratio = 255;  // of the LZ4 block format: bounds what a corrupt size can allocate

enum MessageKind : uint64_t { kEnd = 0, kSetStoreInfo = 1, kArrowMsg = 2, kBlueprintActivation = 3 };

uint64_t readU64(const uint8_t* bytes) {
  uint64_t value = 0;
  for (int i = 7; i >= 0; --i) {
    value = (value << 8U) | bytes[i];
  }
  return value;
}

/// Minimal protobuf wire-format cursor. The envelope has a handful of fields, which does not justify a protobuf
/// dependency (it would also collide with the one Arrow's CMake config looks for).
class ProtoReader {
 public:
  explicit ProtoReader(PJ::Span<const uint8_t> bytes) : bytes_(bytes) {}

  /// Advances to the next field; false at the end or on malformed input (see ok()).
  bool next() {
    if (!ok_ || position_ >= bytes_.size()) {
      return false;
    }
    const uint64_t key = varint();
    field_ = key >> 3U;
    value_ = 0;
    payload_ = {};
    switch (key & 7U) {
      case 0:
        value_ = varint();
        break;
      case 1:
        ok_ = ok_ && skip(8);
        break;
      case 2: {
        const uint64_t size = varint();
        if (!ok_ || size > bytes_.size() - position_) {
          ok_ = false;
          break;
        }
        payload_ = PJ::Span<const uint8_t>(bytes_.data() + position_, static_cast<size_t>(size));
        payload_offset_ = position_;
        position_ += static_cast<size_t>(size);
        break;
      }
      case 5:
        ok_ = ok_ && skip(4);
        break;
      default:
        ok_ = false;
    }
    return ok_;
  }

  [[nodiscard]] bool ok() const {
    return ok_;
  }
  [[nodiscard]] uint64_t field() const {
    return field_;
  }
  [[nodiscard]] uint64_t value() const {
    return value_;
  }
  [[nodiscard]] PJ::Span<const uint8_t> payload() const {
    return payload_;
  }
  [[nodiscard]] size_t payloadOffset() const {
    return payload_offset_;
  }

 private:
  uint64_t varint() {
    uint64_t result = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
      if (position_ >= bytes_.size()) {
        break;
      }
      const uint8_t byte = bytes_.data()[position_++];
      result |= static_cast<uint64_t>(byte & 0x7FU) << shift;
      if ((byte & 0x80U) == 0) {
        return result;
      }
    }
    ok_ = false;
    return 0;
  }
  bool skip(size_t count) {
    if (count > bytes_.size() - position_) {
      return false;
    }
    position_ += count;
    return true;
  }

  PJ::Span<const uint8_t> bytes_;
  size_t position_ = 0;
  uint64_t field_ = 0;
  uint64_t value_ = 0;
  PJ::Span<const uint8_t> payload_;
  size_t payload_offset_ = 0;
  bool ok_ = true;
};

std::optional<StoreId> parseStoreId(PJ::Span<const uint8_t> bytes) {
  StoreId store;
  ProtoReader reader(bytes);
  while (reader.next()) {
    if (reader.field() == 1) {
      store.is_blueprint = reader.value() == 2;
    } else if (reader.field() == 2) {
      const auto text = reader.payload();
      store.recording_id.assign(text.begin(), text.end());
    }
  }
  return reader.ok() ? std::optional(store) : std::nullopt;
}

}  // namespace

PJ::Expected<ChunkMessage> parseArrowMsg(PJ::Span<const uint8_t> message, uint64_t file_offset) {
  ChunkMessage out;
  uint64_t compression = 0;
  uint64_t encoding = 0;
  ProtoReader reader(message);
  while (reader.next()) {
    switch (reader.field()) {
      case 1: {
        auto store = parseStoreId(reader.payload());
        if (!store) {
          return PJ::unexpected(std::string("malformed store id"));
        }
        out.store = std::move(*store);
        break;
      }
      case 2:
        compression = reader.value();
        break;
      case 3:
        out.ref.uncompressed_size = reader.value();
        break;
      case 4:
        encoding = reader.value();
        break;
      case 5:
        out.ref.offset = file_offset + reader.payloadOffset();
        out.ref.size = reader.payload().size();
        break;
      default:
        break;
    }
  }
  if (!reader.ok()) {
    return PJ::unexpected(std::string("malformed message envelope"));
  }
  if (encoding != 1) {
    return PJ::unexpected("unknown payload encoding " + std::to_string(encoding));
  }
  if (compression > 2) {
    return PJ::unexpected("unknown payload compression " + std::to_string(compression));
  }
  out.ref.lz4 = compression == 2;
  if (out.ref.lz4 && out.ref.uncompressed_size / kMaxLz4Ratio > out.ref.size) {
    return PJ::unexpected(std::string("implausible uncompressed size"));
  }
  return out;
}

PJ::Expected<std::shared_ptr<RrdFile>> RrdFile::open(const std::string& utf8_path) {
  auto file = std::make_shared<RrdFile>();
  file->stream_.open(PJ::utf8_path::pathFromUtf8(utf8_path), std::ios::binary | std::ios::ate);
  if (!file->stream_) {
    return PJ::unexpected("cannot open file: " + utf8_path);
  }
  file->file_size_ = static_cast<uint64_t>(file->stream_.tellg());
  if (auto status = file->scan(); !status) {
    return PJ::unexpected(status.error());
  }
  return file;
}

bool RrdFile::readAt(uint64_t offset, uint8_t* out, uint64_t size) {
  if (offset > file_size_ || size > file_size_ - offset) {
    return false;
  }
  const std::lock_guard lock(mutex_);
  stream_.clear();
  stream_.seekg(static_cast<std::streamoff>(offset));
  stream_.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(size));
  return static_cast<bool>(stream_);
}

PJ::Status RrdFile::scan() {
  uint64_t position = 0;
  bool expect_stream_header = true;
  size_t bad_envelopes = 0;
  std::string first_bad;
  std::vector<uint8_t> payload;

  while (position < file_size_) {
    if (expect_stream_header) {
      uint8_t header[kStreamHeaderSize];
      const bool first = position == 0;
      const bool complete = readAt(position, header, kStreamHeaderSize);
      if (!complete || std::memcmp(header, "RRF2", 4) != 0) {
        if (!first) {
          damage_ = "unrecognized data after byte " + std::to_string(position);
          break;
        }
        if (complete && std::memcmp(header, "RRF", 3) == 0) {
          return PJ::unexpected(std::string("the file was written by a Rerun version older than 0.23"));
        }
        return PJ::unexpected(std::string("not a Rerun .rrd file"));
      }
      // Major 0 minor < 23 never shipped a stable RRF2: Rerun itself refuses those files.
      if (header[4] == 0 && header[5] < 23) {
        return PJ::unexpected(
            "the file was written by Rerun 0." + std::to_string(header[5]) +
            "; versions before 0.23 are not supported");
      }
      if (header[9] != kSerializerProtobuf) {
        return PJ::unexpected("unsupported .rrd serializer " + std::to_string(header[9]));
      }
      position += kStreamHeaderSize;
      expect_stream_header = false;
      continue;
    }

    uint8_t header[kMessageHeaderSize];
    if (!readAt(position, header, kMessageHeaderSize)) {
      damage_ = "the file is truncated";
      break;
    }
    const uint64_t kind = readU64(header);
    if (kind > kBlueprintActivation) {
      // Streams can be concatenated (`cat a.rrd b.rrd`), and one that was not closed has no end marker.
      if (std::memcmp(header, "RRF2", 4) == 0) {
        expect_stream_header = true;
        continue;
      }
      damage_ = "unrecognized data after byte " + std::to_string(position);
      break;
    }
    const uint64_t size = readU64(header + 8);
    position += kMessageHeaderSize;
    if (size > file_size_ - position) {
      damage_ = "the file is truncated";
      break;
    }

    if (kind == kArrowMsg) {
      payload.resize(static_cast<size_t>(size));
      if (!readAt(position, payload.data(), size)) {
        damage_ = "read error at byte " + std::to_string(position);
        break;
      }
      auto message = parseArrowMsg(PJ::Span<const uint8_t>(payload.data(), payload.size()), position);
      if (message) {
        chunks_.push_back(std::move(*message));
      } else if (bad_envelopes++ == 0) {
        first_bad = message.error();
      }
    }
    position += size;

    if (kind == kEnd) {
      // Rerun 0.27+ appends a fixed-size footer; earlier versions end here.
      uint8_t footer[kStreamFooterSize];
      if (readAt(position, footer, kStreamFooterSize) && std::memcmp(footer + kFooterMagicOffset, "RRF2FOOT", 8) == 0) {
        position += kStreamFooterSize;
      }
      expect_stream_header = true;
    }
  }

  if (bad_envelopes > 0) {
    damage_ += (damage_.empty() ? "" : "; ") + std::to_string(bad_envelopes) + " unreadable message(s): " + first_bad;
  }
  if (file_size_ == 0) {
    return PJ::unexpected(std::string("the file is empty"));
  }
  return PJ::okStatus();
}

PJ::Expected<std::shared_ptr<arrow::RecordBatch>> RrdFile::readBatch(const ChunkRef& ref) {
  constexpr auto kMaxSize = static_cast<uint64_t>(std::numeric_limits<int32_t>::max()) * 4;
  if (ref.size > file_size_ || ref.uncompressed_size > kMaxSize) {
    return PJ::unexpected(std::string("implausible chunk size"));
  }
  const auto fail = [](const arrow::Status& status) { return PJ::unexpected(status.ToString()); };

  auto allocated = arrow::AllocateBuffer(static_cast<int64_t>(ref.size));
  if (!allocated.ok()) {
    return fail(allocated.status());
  }
  std::shared_ptr<arrow::Buffer> buffer = std::move(*allocated);
  if (!readAt(ref.offset, buffer->mutable_data(), ref.size)) {
    return PJ::unexpected(std::string("read error"));
  }

  if (ref.lz4) {
    // Compression::LZ4 is the raw block format, which is what Rerun writes (LZ4_FRAME is the framed one).
    auto codec = arrow::util::Codec::Create(arrow::Compression::LZ4);
    if (!codec.ok()) {
      return fail(codec.status());
    }
    auto plain = arrow::AllocateBuffer(static_cast<int64_t>(ref.uncompressed_size));
    if (!plain.ok()) {
      return fail(plain.status());
    }
    auto size = (*codec)->Decompress(buffer->size(), buffer->data(), (*plain)->size(), (*plain)->mutable_data());
    if (!size.ok()) {
      return fail(size.status());
    }
    if (*size != (*plain)->size()) {
      return PJ::unexpected(std::string("short LZ4 payload"));
    }
    buffer = std::move(*plain);
  }

  // Nothing obliges the writer to align its buffers, and the arrays are read through typed pointers.
  auto options = arrow::ipc::IpcReadOptions::Defaults();
  options.ensure_alignment = arrow::ipc::Alignment::kDataTypeSpecificAlignment;
  auto reader = arrow::ipc::RecordBatchStreamReader::Open(std::make_shared<arrow::io::BufferReader>(buffer), options);
  if (!reader.ok()) {
    return fail(reader.status());
  }
  std::shared_ptr<arrow::RecordBatch> batch;
  if (auto status = (*reader)->ReadNext(&batch); !status.ok()) {
    return fail(status);
  }
  if (batch == nullptr) {
    return PJ::unexpected(std::string("no record batch in the chunk"));
  }
  // The offsets come from the file: everything downstream indexes with them unchecked.
  if (auto status = batch->ValidateFull(); !status.ok()) {
    return fail(status);
  }
  return batch;
}

}  // namespace pj_rerun
