// SPDX-License-Identifier: MIT
#include "rrd_file.hpp"

#include <arrow/io/memory.h>
#include <arrow/ipc/reader.h>
#include <arrow/util/compression.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <pj_utf8_path/utf8_path.hpp>

namespace pj_rerun {
namespace {

constexpr uint64_t kStreamHeaderSize = 12;
constexpr uint64_t kMessageHeaderSize = 16;
// Stream footer: n entries {u64 offset, u64 size, u32 crc}, "RRF2FOOT", u32 n.
constexpr uint64_t kFooterEntrySize = 20;
constexpr uint64_t kFooterTailSize = 12;
constexpr uint64_t kMaxFooterEntries = 256;
constexpr uint64_t kEnvelopePrefixSize = 1024;
constexpr uint8_t kSerializerProtobuf = 2;
constexpr uint64_t kMaxLz4Ratio = 255;  // of the LZ4 block format: bounds what a corrupt size can allocate

enum MessageKind : uint64_t { kEnd = 0, kSetStoreInfo = 1, kArrowMsg = 2, kBlueprintActivation = 3 };

uint32_t readU32(const uint8_t* bytes) {
  uint32_t value = 0;
  for (int i = 3; i >= 0; --i) {
    value = (value << 8U) | bytes[i];
  }
  return value;
}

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
  /// `bytes` are the first ones of a message of `message_size` bytes.
  ProtoReader(PJ::Span<const uint8_t> bytes, uint64_t message_size) : bytes_(bytes), message_size_(message_size) {}

  /// Advances to the next field; false at the end of the bytes or on malformed input (see ok()).
  bool next() {
    if (!ok_ || position_ >= bytes_.size()) {
      return false;
    }
    const uint64_t key = varint();
    field_ = key >> 3U;
    value_ = 0;
    payload_ = {};
    payload_size_ = 0;
    switch (key & 7U) {
      case 0:
        value_ = varint();
        break;
      case 1:
        ok_ = ok_ && skip(8);
        break;
      case 2: {
        payload_size_ = varint();
        if (!ok_ || payload_size_ > message_size_ - position_) {
          ok_ = false;
          break;
        }
        if (payload_size_ <= bytes_.size() - position_) {
          payload_ = PJ::Span<const uint8_t>(bytes_.data() + position_, static_cast<size_t>(payload_size_));
        }
        payload_offset_ = position_;
        position_ += payload_size_;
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
  /// Empty when the bytes at hand do not contain it whole: compare with payloadSize().
  [[nodiscard]] PJ::Span<const uint8_t> payload() const {
    return payload_;
  }
  [[nodiscard]] uint64_t payloadSize() const {
    return payload_size_;
  }
  [[nodiscard]] uint64_t payloadOffset() const {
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
  uint64_t message_size_ = 0;
  uint64_t position_ = 0;
  uint64_t field_ = 0;
  uint64_t value_ = 0;
  PJ::Span<const uint8_t> payload_;
  uint64_t payload_size_ = 0;
  uint64_t payload_offset_ = 0;
  bool ok_ = true;
};

std::optional<StoreId> parseStoreId(PJ::Span<const uint8_t> bytes) {
  StoreId store;
  ProtoReader reader(bytes, bytes.size());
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

PJ::Expected<ChunkMessage> parseArrowMsg(PJ::Span<const uint8_t> prefix, uint64_t message_size, uint64_t file_offset) {
  ChunkMessage out;
  uint64_t compression = 0;
  uint64_t encoding = 0;
  bool has_payload = false;
  ProtoReader reader(prefix, message_size);
  while (reader.next()) {
    switch (reader.field()) {
      case 1: {
        auto store = parseStoreId(reader.payload());
        if (!store || reader.payload().size() != reader.payloadSize()) {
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
        out.ref.size = reader.payloadSize();
        has_payload = true;
        break;
      default:
        break;
    }
  }
  if (!reader.ok() || !has_payload) {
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

PJ::Expected<ChunkMessage> RrdFile::readEnvelope(uint64_t offset, uint64_t size) {
  std::vector<uint8_t> bytes;
  const auto parseFirst = [&](uint64_t count) -> PJ::Expected<ChunkMessage> {
    bytes.resize(static_cast<size_t>(count));
    if (!readAt(offset, bytes.data(), count)) {
      return PJ::unexpected("read error at byte " + std::to_string(offset));
    }
    return parseArrowMsg(PJ::Span<const uint8_t>(bytes.data(), bytes.size()), size, offset);
  };
  if (size > kEnvelopePrefixSize) {
    if (auto message = parseFirst(kEnvelopePrefixSize)) {
      return message;
    }
  }
  return parseFirst(size);
}

uint64_t RrdFile::footerSize(uint64_t offset) {
  std::vector<uint8_t> bytes(
      static_cast<size_t>(std::min(file_size_ - offset, kMaxFooterEntries * kFooterEntrySize + kFooterTailSize)));
  if (!readAt(offset, bytes.data(), bytes.size())) {
    return 0;
  }
  for (size_t at = 0; at + kFooterTailSize <= bytes.size(); at += kFooterEntrySize) {
    if (std::memcmp(bytes.data() + at, "RRF2FOOT", 8) == 0 && readU32(bytes.data() + at + 8) == at / kFooterEntrySize) {
      return at + kFooterTailSize;
    }
  }
  return 0;
}

PJ::Status RrdFile::scan() {
  uint64_t position = 0;
  bool expect_stream_header = true;
  bool keeps_unlogged = false;
  size_t bad_envelopes = 0;
  std::string first_bad;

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
      keeps_unlogged = header[4] == 0 && header[5] < 28;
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
    // Streams can be concatenated (`cat a.rrd b.rrd`), and one that was not closed has no end marker.
    if (std::memcmp(header, "RRF2", 4) == 0) {
      expect_stream_header = true;
      continue;
    }
    const uint64_t size = readU64(header + 8);
    if (size > file_size_ - position - kMessageHeaderSize) {
      damage_ = kind > kBlueprintActivation ? "unrecognized data after byte " + std::to_string(position)
                                            : std::string("the file is truncated");
      break;
    }
    position += kMessageHeaderSize;

    if (kind == kArrowMsg) {
      if (auto message = readEnvelope(position, size)) {
        message->ref.keeps_unlogged = keeps_unlogged;
        chunks_.push_back(std::move(*message));
      } else if (bad_envelopes++ == 0) {
        first_bad = message.error();
      }
    }
    position += size;

    if (kind == kEnd) {
      // Rerun 0.27+ appends a footer; earlier versions end here.
      position += footerSize(position);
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
  constexpr uint64_t kMaxSize = uint64_t{2} << 30U;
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
