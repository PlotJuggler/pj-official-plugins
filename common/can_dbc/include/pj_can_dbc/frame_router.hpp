#pragma once

// CanFrameRouter: the per-frame step shared by the candump importer and the live CAN streamer. One call per
// CAN frame, in two stages:
//   1. assemble: a frame becomes a complete message. Most frames are one already; an NMEA 2000 fast-packet
//      frame goes through the bus's FastPacketAssembler and yields a message only when it completes one.
//   2. publish: the message is decoded with the bus's dictionary and appended as one row to its topic,
//      "CAN/<bus>/<Message>", or under J1939 / NMEA 2000 "CAN/<bus>/<Message>/0x<SA>[/0x<DA>]". Signals whose
//      value is "not available" are left out of the row; a message with nothing else gets no row (and creates no
//      topic). A frame that cannot be decoded is counted and, with the raw fallback on, appended to
//      "CAN/<bus>/0x<ID>" as byte0..byteN fields.
// The protocol comes from the bus's decoder (CanDecoder::setProtocol).

#include <array>
#include <cstdint>
#include <optional>
#include <pj_base/sdk/plugin_data_api.hpp>
#include <pj_can_dbc/can_decoder.hpp>
#include <pj_can_dbc/fast_packet.hpp>
#include <pj_can_dbc/signal_row.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pj_can_dbc {

/// What route() did with the frames so far. Every frame that is a message on its own lands in exactly one of
/// `decoded`, `unmatched`, `undecodable`, `no_dictionary`; a fast-packet message counts once, when it completes.
struct RouterCounts {
  std::uint64_t decoded = 0;               ///< messages decoded into a message topic
  std::uint64_t unmatched = 0;             ///< the bus's dictionary has no message with that id
  std::uint64_t undecodable = 0;           ///< the id matched but the payload could not be decoded (truncated)
  std::uint64_t no_dictionary = 0;         ///< the bus has no dictionary
  std::uint64_t decoded_topics = 0;        ///< distinct message topics created by decoded messages
  std::uint64_t fast_packet_messages = 0;  ///< of `decoded`: NMEA 2000 messages reassembled from several frames
  std::uint64_t not_available_values = 0;  ///< J1939 / NMEA 2000 signal values "not available", left out of rows
};

class CanFrameRouter {
 public:
  /// Largest payload (CAN FD) the raw fallback publishes: fields byte0..byte63.
  static constexpr std::size_t kMaxRawBytes = 64;

  /// `raw_fallback`: also publish frames that were not decoded as raw byte topics.
  explicit CanFrameRouter(bool raw_fallback);

  // Pinned in place: `current_` points into this object's own `buses_`, so a copy or move would leave it pointing
  // into the source. Construct it where it will live (e.g. std::optional::emplace).
  CanFrameRouter(const CanFrameRouter&) = delete;
  CanFrameRouter& operator=(const CanFrameRouter&) = delete;
  CanFrameRouter(CanFrameRouter&&) = delete;
  CanFrameRouter& operator=(CanFrameRouter&&) = delete;

  /// Dictionary for `bus`; nullptr = no dictionary on that bus. Not owned: it must outlive the router. May be
  /// called at any time, but only affects frames routed afterwards. Replacing a bus's decoder forgets its
  /// decoded-message topics (the new dictionary may name an id differently) and drops its unfinished fast-packet
  /// messages (counted in droppedFastPacketFrames()); its raw topics are kept.
  void setDecoder(std::string bus, const CanDecoder* decoder);

  /// Routes one frame. Rows go to `host` with timestamp `ts_ns` (absolute nanoseconds); a fast-packet message
  /// gets its first frame's timestamp. A topic the host refuses to create drops that message.
  void route(
      const PJ::sdk::SourceWriteHostView& host, std::string_view bus, std::uint32_t can_id, bool extended,
      const std::vector<std::uint8_t>& data, std::int64_t ts_ns);

  const RouterCounts& counts() const {
    return counts_;
  }

  /// NMEA 2000 fast-packet frames that never became part of a decoded message: those of dropped messages
  /// (missing, out of order or short frames) plus, once the input has ended, those of unfinished ones.
  std::uint64_t droppedFastPacketFrames() const;

 private:
  /// Per-bus decode/topic state. Keyed internally by (id << 1) | extended rather than a per-frame string.
  struct BusState {
    const CanDecoder* decoder = nullptr;
    std::unordered_map<std::uint64_t, PJ::sdk::TopicHandle> decoded;
    std::unordered_map<std::uint64_t, PJ::sdk::TopicHandle> raw;
    FastPacketAssembler fast_packets;  // used only when the decoder's protocol is NMEA 2000
  };

  /// Stage 1 output: one complete message, ready to decode.
  struct Message {
    const std::vector<std::uint8_t>* payload = nullptr;
    std::int64_t ts_ns = 0;
    bool fast_packet = false;  ///< reassembled from several frames; decoded with a variable length
  };

  /// Stage 1: the complete message this frame is or completes, if any.
  std::optional<Message> assemble(
      BusState& state, std::uint32_t can_id, bool extended, const std::vector<std::uint8_t>& data, std::int64_t ts_ns);

  /// Stage 2: decodes `message` and appends its row, or counts it and publishes the raw fallback.
  void publish(
      const PJ::sdk::SourceWriteHostView& host, BusState& state, std::string_view bus, std::uint32_t can_id,
      bool extended, const Message& message);

  void publishRaw(
      const PJ::sdk::SourceWriteHostView& host, BusState& state, std::string_view bus, std::uint32_t can_id,
      bool extended, const std::vector<std::uint8_t>& data, std::int64_t ts_ns);

  bool raw_fallback_;
  RouterCounts counts_;
  std::uint64_t dropped_by_replacement_ = 0;  ///< fast-packet frames dropped when a bus's decoder was replaced
  // node-based: a BusState pointer stays valid across later insertions.
  std::unordered_map<std::string, BusState> buses_;
  // The bus bucket is resolved on a bus-name CHANGE only: a capture typically stays on one interface for long runs.
  std::string last_bus_;
  BusState* current_ = nullptr;
  std::optional<FastPacketAssembler::Message> assembled_;  ///< owns the payload of the last reassembled message
  SignalRowBuilder decoded_row_builder_;
  std::array<std::string, kMaxRawBytes> byte_field_names_;
  std::vector<PJ::sdk::NamedFieldValue> raw_fields_;
};

}  // namespace pj_can_dbc
