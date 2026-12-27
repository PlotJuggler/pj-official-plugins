// SPDX-License-Identifier: MIT
#pragma once

#include <arrow/api.h>

#include <cstdint>
#include <fstream>
#include <memory>
#include <mutex>
#include <pj_base/expected.hpp>
#include <pj_base/span.hpp>
#include <string>
#include <vector>

namespace pj_rerun {

/// Which store of the file a chunk belongs to. One file can hold several recordings, and usually also holds a
/// blueprint (the Rerun viewer's layout, which is not data).
struct StoreId {
  bool is_blueprint = false;
  std::string recording_id;
};

/// Where the Arrow payload of one `ArrowMsg` lies in the file, so it can be read again on demand.
struct ChunkRef {
  uint64_t offset = 0;
  uint64_t size = 0;
  uint64_t uncompressed_size = 0;
  bool lz4 = false;
  /// Written before Rerun 0.28: a row of a transform, instance pose or pinhole keeps the components it does not log.
  /// Later ones replace the previous row as a whole.
  bool keeps_unlogged = false;
};

struct ChunkMessage {
  StoreId store;
  ChunkRef ref;
};

/// Parses the envelope of the `ArrowMsg` protobuf of `message_size` bytes found at `file_offset`. `prefix` holds its
/// first bytes: it must reach the length of the Arrow payload, not the payload itself. Fails when it is too short.
[[nodiscard]] PJ::Expected<ChunkMessage> parseArrowMsg(
    PJ::Span<const uint8_t> prefix, uint64_t message_size, uint64_t file_offset);

/// Reader of the RRF2 container (Rerun 0.23 and later): a 12-byte stream header, then messages made of a 16-byte
/// header (kind, length) and a payload. Thread-safe: the host fetches lazy objects from its own threads.
class RrdFile {
 public:
  /// Scans the message headers and envelopes; no Arrow payload is decoded.
  [[nodiscard]] static PJ::Expected<std::shared_ptr<RrdFile>> open(const std::string& utf8_path);

  [[nodiscard]] const std::vector<ChunkMessage>& chunks() const {
    return chunks_;
  }
  /// Set when the scan stopped before the end of the file (an interrupted recording, trailing garbage). The chunks
  /// found up to there are valid.
  [[nodiscard]] const std::string& damage() const {
    return damage_;
  }

  /// Reads, decompresses and validates one chunk.
  [[nodiscard]] PJ::Expected<std::shared_ptr<arrow::RecordBatch>> readBatch(const ChunkRef& ref);

 private:
  [[nodiscard]] PJ::Status scan();
  [[nodiscard]] PJ::Expected<ChunkMessage> readEnvelope(uint64_t offset, uint64_t size);
  /// Size of the stream footer at `offset`; 0 when there is none.
  [[nodiscard]] uint64_t footerSize(uint64_t offset);
  [[nodiscard]] bool readAt(uint64_t offset, uint8_t* out, uint64_t size);

  std::mutex mutex_;
  std::ifstream stream_;
  uint64_t file_size_ = 0;
  std::vector<ChunkMessage> chunks_;
  std::string damage_;
};

}  // namespace pj_rerun
