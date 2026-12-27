#include <algorithm>
#include <cstddef>
#include <pj_can_dbc/can_topic.hpp>
#include <pj_can_dbc/frame_router.hpp>
#include <pj_can_dbc/j1939.hpp>
#include <utility>

namespace pj_can_dbc {

namespace {

std::uint64_t frameKey(std::uint32_t can_id, bool extended) {
  return (static_cast<std::uint64_t>(can_id) << 1) | (extended ? 1u : 0u);
}

/// J1939 / NMEA 2000: an extended frame finds its message by PGN, and its topic also names the source.
bool byPgn(const CanDecoder* decoder, bool extended) {
  return decoder != nullptr && decoder->protocol() != CanProtocol::kRaw && extended;
}

}  // namespace

CanFrameRouter::CanFrameRouter(bool raw_fallback) : raw_fallback_(raw_fallback) {
  for (std::size_t i = 0; i < byte_field_names_.size(); ++i) {
    byte_field_names_[i] = "byte" + std::to_string(i);
  }
}

void CanFrameRouter::setDecoder(std::string bus, const CanDecoder* decoder) {
  BusState& state = buses_[std::move(bus)];
  state.decoder = decoder;
  state.decoded.clear();
  // The new dictionary may not call those ids fast packets: their unfinished messages are lost.
  dropped_by_replacement_ += state.fast_packets.droppedFrames() + state.fast_packets.pendingFrames();
  state.fast_packets = FastPacketAssembler{};
}

std::uint64_t CanFrameRouter::droppedFastPacketFrames() const {
  std::uint64_t dropped = dropped_by_replacement_;
  for (const auto& [bus, state] : buses_) {
    dropped += state.fast_packets.droppedFrames() + state.fast_packets.pendingFrames();
  }
  return dropped;
}

void CanFrameRouter::route(
    const PJ::sdk::SourceWriteHostView& host, std::string_view bus, std::uint32_t can_id, bool extended,
    const std::vector<std::uint8_t>& data, std::int64_t ts_ns) {
  if (current_ == nullptr || bus != last_bus_) {
    last_bus_.assign(bus);
    current_ = &buses_[last_bus_];
  }
  BusState& state = *current_;
  if (const auto message = assemble(state, can_id, extended, data, ts_ns)) {
    publish(host, state, bus, can_id, extended, *message);
  }
}

std::optional<CanFrameRouter::Message> CanFrameRouter::assemble(
    BusState& state, std::uint32_t can_id, bool extended, const std::vector<std::uint8_t>& data, std::int64_t ts_ns) {
  if (state.decoder == nullptr || !state.decoder->isFastPacket(can_id, extended)) {
    return Message{.payload = &data, .ts_ns = ts_ns, .fast_packet = false};
  }
  assembled_ = state.fast_packets.add(can_id, data, ts_ns);
  if (!assembled_) {
    return std::nullopt;  // the message is not complete yet, or this frame dropped it
  }
  return Message{.payload = &assembled_->payload, .ts_ns = assembled_->timestamp_ns, .fast_packet = true};
}

void CanFrameRouter::publish(
    const PJ::sdk::SourceWriteHostView& host, BusState& state, std::string_view bus, std::uint32_t can_id,
    bool extended, const Message& message) {
  DecodeResult result = DecodeResult::kNoMatch;
  std::vector<DecodedSignal> signals;
  if (state.decoder != nullptr) {
    signals = state.decoder->decode(can_id, extended, *message.payload, result, message.fast_packet);
  }

  if (result == DecodeResult::kDecoded && !signals.empty()) {
    ++counts_.decoded;
    if (message.fast_packet) {
      ++counts_.fast_packet_messages;
    }
    const auto missing = static_cast<std::size_t>(
        std::count_if(signals.begin(), signals.end(), [](const DecodedSignal& sig) { return sig.not_available; }));
    counts_.not_available_values += missing;
    if (missing == signals.size()) {
      return;  // every value is "not available": nothing to plot
    }
    const bool by_pgn = byPgn(state.decoder, extended);
    // By PGN, one topic per sender: the priority bits do not split it.
    const std::uint64_t key = by_pgn ? frameKey(withoutPriority(can_id), true) : frameKey(can_id, extended);
    auto it = state.decoded.find(key);
    if (it == state.decoded.end()) {
      const std::string message_name = state.decoder->messageName(can_id, extended);
      auto topic =
          host.ensureTopic(by_pgn ? pgnTopicName(bus, message_name, can_id) : canTopicName(bus, message_name, can_id));
      if (!topic) {
        return;  // best-effort: this message is dropped
      }
      it = state.decoded.emplace(key, *topic).first;
      ++counts_.decoded_topics;
    }
    (void)host.appendRecord(it->second, PJ::Timestamp{message.ts_ns}, decoded_row_builder_.build(signals));
    return;
  }

  if (state.decoder == nullptr) {
    ++counts_.no_dictionary;
  } else if (result == DecodeResult::kUndecodable) {
    ++counts_.undecodable;
  } else {
    ++counts_.unmatched;
  }

  // A fast packet's frames are no message on their own: not shown as raw bytes.
  if (raw_fallback_ && !message.fast_packet) {
    publishRaw(host, state, bus, can_id, extended, *message.payload, message.ts_ns);
  }
}

void CanFrameRouter::publishRaw(
    const PJ::sdk::SourceWriteHostView& host, BusState& state, std::string_view bus, std::uint32_t can_id,
    bool extended, const std::vector<std::uint8_t>& data, std::int64_t ts_ns) {
  const std::uint64_t key = frameKey(can_id, extended);
  auto it = state.raw.find(key);
  if (it == state.raw.end()) {
    auto topic = host.ensureTopic(canTopicName(bus, std::string(), can_id));
    if (!topic) {
      return;
    }
    it = state.raw.emplace(key, *topic).first;
  }
  const std::size_t count = std::min(data.size(), kMaxRawBytes);
  raw_fields_.clear();
  raw_fields_.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    raw_fields_.push_back({.name = byte_field_names_[i], .value = static_cast<std::int64_t>(data[i])});
  }
  (void)host.appendRecord(
      it->second, PJ::Timestamp{ts_ns},
      PJ::Span<const PJ::sdk::NamedFieldValue>(raw_fields_.data(), raw_fields_.size()));
}

}  // namespace pj_can_dbc
