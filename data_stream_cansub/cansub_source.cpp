#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <pj_base/sdk/data_source_patterns.hpp>
#include <pj_can_dbc/can_decoder.hpp>
#include <pj_can_dbc/can_topic.hpp>
#include <pj_can_dbc/fast_packet.hpp>
#include <pj_can_dbc/signal_row.hpp>
#include <pj_websocket/source_connection.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cansub_claims.hpp"
#include "cansub_dialog.hpp"
#include "cansub_frame_decoder.hpp"
#include "cansub_manifest.hpp"
#include "cansub_phy.hpp"
#include "cansub_rest.hpp"
#include "cansub_root_ca.hpp"

namespace {

using Level = PJ::DataSourceMessageLevel;

std::uint64_t frameKey(std::uint32_t can_id, bool extended) {
  return (static_cast<std::uint64_t>(can_id) << 1) | (extended ? 1u : 0u);
}

/// webCAN's rule (TIME_SYNC_THRESHOLD_MS): a device clock within this of the PC clock is trusted. After
/// power-up a CANsub counts from 2025-01-01 until PTP or a client sets its clock.
constexpr std::chrono::milliseconds kTimeSyncThresholdMs{5000};

/// Deadlines the source enforces by polling; tests shorten them.
struct CansubConnectionOptions {
  std::chrono::milliseconds connect{5000};
  /// A lost stream, or a channel in use, is tried again after this delay. The CANsub needs about 3 s
  /// after a client left before the channel opens cleanly again.
  std::chrono::milliseconds reconnect{3000};
};

/// Live CAN from a CANsub (CSS Electronics) over its WebSocket API, decoded with a DBC like the CAN
/// loaders: one topic per message ("CAN/ch<N>/<message>", plus the source address under J1939 /
/// NMEA 2000), and optionally one raw topic per undecoded ID ("CAN/ch<N>/0x<id>", byte0..byteN).
class CansubSource : public PJ::StreamSourceBase {
 public:
  explicit CansubSource(CansubConnectionOptions options = {})
      : retry_delay_(options.reconnect),
        connection_(
            {.name = "CANsub",
             .connect = options.connect,
             .reconnect = std::nullopt,  // the source re-dials itself, after the REST steps
             .inbound_queue_bytes = PJ::WebSocket::EventQueue::kDefaultMaxBytes,
             .client = {.ca_pem = kCansubRootCa}},
            {[this](bool /*reconnected*/) { onOpen(); }, [](const std::string& /*text*/) {},
             [this](std::string&& bytes) { onBinary(bytes); },
             [this](Level level, const std::string& message) { runtimeHost().reportMessage(level, message); }}) {
    for (std::size_t i = 0; i < byte_field_names_.size(); ++i) {
      byte_field_names_[i] = "byte" + std::to_string(i);
    }
  }

  PJ_borrowed_dialog_t getDialog() override {
    return PJ::borrowDialog(dialog_);
  }

  uint64_t extraCapabilities() const override {
    return PJ::kCapabilityDirectIngest | PJ::kCapabilityHasDialog;
  }

  std::string saveConfig() const override {
    return dialog_.saveConfig();
  }

  PJ::Status loadConfig(std::string_view config_json) override {
    if (!dialog_.loadConfig(config_json)) {
      return PJ::unexpected(std::string("invalid config: expected a JSON object with the CANsub \"host\""));
    }
    return PJ::okStatus();
  }

  PJ::Status onStart() override {
    std::string error;
    const std::string url = dialog_.url(&error);
    if (url.empty()) {
      return PJ::unexpected(error);
    }
    bus_ = "ch" + std::to_string(dialog_.channel());
    decoder_.emplace();
    if (!dialog_.dbcPath().empty()) {
      if (auto status = decoder_->loadDbcFile(dialog_.dbcPath()); !status) {
        runtimeHost().reportMessage(Level::kWarning, status.error() + "; streaming raw frames only");
        decoder_.reset();
      } else {
        decoder_->setProtocol(dialog_.protocol());
      }
    } else {
      decoder_.reset();
    }
    raw_frames_ = dialog_.rawFrames() || !decoder_;
    phy_json_ = cansub::phyJson(dialog_.phy());
    channel_key_ = dialog_.channelKey();
    step_ = cansub::ChannelClaims::instance().claim(channel_key_, this) ? Step::kHandover : Step::kRetry;
    retry_at_ = std::chrono::steady_clock::now();
    auto status = advance();
    if (!status) {
      cansub::ChannelClaims::instance().connected(this);
      cansub::ChannelClaims::instance().release(channel_key_, this);
    }
    return status;
  }

  PJ::Status onPoll() override {
    if (step_ != Step::kIdle && !cansub::ChannelClaims::instance().owns(channel_key_, this)) {
      handOver();
      return PJ::okStatus();
    }
    if (auto status = advance(); !status || step_ != Step::kStreaming) {
      return status;
    }
    auto status = connection_.poll();
    if (status || !opened_) {
      return status;  // the first connection of a start failing stops the stream
    }
    runtimeHost().reportMessage(Level::kWarning, "CANsub connection lost; reconnecting");
    retry();
    return PJ::okStatus();
  }

  void onStop() override {
    connection_.stop();
    cansub::ChannelClaims::instance().connected(this);
    cansub::ChannelClaims::instance().release(channel_key_, this);
    call_.reset();
    step_ = Step::kIdle;
    opened_ = false;
    busy_reported_ = false;
    frame_decoder_.reset();
    decoded_topics_.clear();
    raw_topics_.clear();
    fast_packets_ = {};
    anchor_ns_.reset();
    clock_set_ = false;
  }

 private:
  enum class Step { kIdle, kHandover, kVersion, kChannel, kPhy, kStreaming, kRetry };

  /// Every connection is preceded by these REST steps: the API version, the channel free, then its PHY
  /// settings, which the CANsub refuses while a client streams the channel and forgets when it restarts.
  void request(Step step) {
    step_ = step;
    const std::string channel = "/api/can/" + std::to_string(dialog_.channel());
    if (step == Step::kVersion) {
      call_ = std::make_unique<cansub::RestCall>("GET", dialog_.restUrl("/api/version"));
    } else if (step == Step::kChannel) {
      call_ = std::make_unique<cansub::RestCall>("GET", dialog_.restUrl(channel));
    } else {
      call_ = std::make_unique<cansub::RestCall>("PUT", dialog_.restUrl(channel + "/phy"), phy_json_);
    }
  }

  /// Applies the REST answers that have arrived, and dials the stream after the last one.
  PJ::Status advance() {
    if (step_ == Step::kHandover) {
      if (const auto released = cansub::ChannelClaims::instance().released(channel_key_)) {
        step_ = Step::kRetry;
        retry_at_ = *released + retry_delay_;  // the CANsub needs this long before the channel opens cleanly
      }
    }
    if (step_ == Step::kRetry && std::chrono::steady_clock::now() >= retry_at_ &&
        cansub::ChannelClaims::instance().connecting(this)) {
      request(Step::kVersion);
    }
    while (call_) {
      const auto response = call_->poll();
      if (!response) {
        return PJ::okStatus();
      }
      call_.reset();
      const std::string channel = "CAN" + std::to_string(dialog_.channel());
      if (response->status == 0 && opened_) {
        retry();  // e.g. the CANsub restarts
      } else if (response->status == 0) {
        return PJ::unexpected("CANsub not reachable at " + dialog_.host() + ": " + response->body);
      } else if (response->status == 404) {
        return PJ::unexpected(channel + " not found on the CANsub");
      } else if (step_ == Step::kVersion && !cansub::apiVersionSupported(response->body)) {
        return PJ::unexpected("CANsub API " + response->body + " is not supported (05.00 or 05.01 needed)");
      } else if (step_ == Step::kVersion) {
        request(Step::kChannel);
      } else if (step_ == Step::kChannel) {
        const auto state = nlohmann::json::parse(response->body, nullptr, false);
        if (state.is_object() && state.value("state", "") == "stopped") {
          request(Step::kPhy);
        } else {
          busy(channel);
        }
      } else if (response->status == 500) {
        busy(channel);
      } else if (response->status != 200) {
        return PJ::unexpected(
            "the CANsub refused the bit rate (HTTP " + std::to_string(response->status) + "): " + response->body);
      } else {
        step_ = Step::kStreaming;
        return connection_.start(dialog_.url());
      }
    }
    return PJ::okStatus();
  }

  void busy(const std::string& channel) {
    if (!busy_reported_) {
      busy_reported_ = true;
      runtimeHost().reportMessage(Level::kWarning, channel + " is in use by another client; retrying");
    }
    retry();
  }

  void retry() {
    connection_.stop();
    cansub::ChannelClaims::instance().connected(this);
    step_ = Step::kRetry;
    retry_at_ = std::chrono::steady_clock::now() + retry_delay_;
  }

  /// A newer CANsub stream of this PlotJuggler took the channel: this one ends, its data staying loaded.
  void handOver() {
    connection_.stop();
    call_.reset();
    step_ = Step::kIdle;
    cansub::ChannelClaims::instance().connected(this);
    cansub::ChannelClaims::instance().release(channel_key_, this);
    const std::string message = "CAN" + std::to_string(dialog_.channel()) + " was taken over by a new CANsub stream";
    runtimeHost().reportMessage(Level::kInfo, message);
    runtimeHost().requestStop(PJ::DataSourceState::kStopped, message);
  }

  /// A device clock that agrees with the PC clock (PTP or a client set it) is used as is, so CANsubs on
  /// one PTP master share a time base. Otherwise it is anchored to the PC clock at the first frame,
  /// keeping the device spacing. The plugin never sets the clock: that would disable PTP until the
  /// next power cycle.
  void onOpen() {
    if (opened_) {
      runtimeHost().reportMessage(Level::kInfo, "Reconnected to CANsub");
    }
    opened_ = true;
    cansub::ChannelClaims::instance().connected(this);
    busy_reported_ = false;
    frame_decoder_.reset();
    fast_packets_ = {};
    anchor_ns_.reset();
    clock_set_ = false;
  }

  void onBinary(const std::string& bytes) {
    frames_.clear();
    frame_decoder_.feed(bytes, frames_);
    for (const auto& frame : frames_) {
      ingest(frame);
    }
  }

  void ingest(const cansub::CanFrame& frame) {
    const auto device_ns = static_cast<std::int64_t>(frame.timestamp_us) * 1000;
    std::int64_t ts_ns = device_ns;
    if (!clock_set_) {
      const auto now_ns =
          std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
              .count();
      const auto threshold_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(kTimeSyncThresholdMs).count();
      if (std::llabs(device_ns - now_ns) <= threshold_ns) {
        clock_set_ = true;  // also when PTP locks mid-stream: from then on device time
      } else {
        if (!anchor_ns_) {
          anchor_ns_ = now_ns - device_ns;
        }
        ts_ns = device_ns + *anchor_ns_;
      }
    }

    if (frame.error || frame.rtr) {
      return;  // error frames are not requested (error_frames off); RTR frames carry no payload
    }

    pj_can_dbc::DecodeResult result = pj_can_dbc::DecodeResult::kNoMatch;
    std::vector<pj_can_dbc::DecodedSignal> signals;
    std::int64_t record_ns = ts_ns;
    bool fast_packet = false;
    if (decoder_) {
      fast_packet = decoder_->isFastPacket(frame.id, frame.extended);
      if (fast_packet) {
        // One frame of an NMEA 2000 fast packet: decoded once complete, at its first frame's time.
        const auto message = fast_packets_.add(frame.id, frame.data, ts_ns);
        if (!message) {
          return;
        }
        record_ns = message->timestamp_ns;
        signals = decoder_->decode(frame.id, frame.extended, message->payload, result, /*variable_length=*/true);
      } else {
        signals = decoder_->decode(frame.id, frame.extended, frame.data, result);
      }
    }

    if (result == pj_can_dbc::DecodeResult::kDecoded && !signals.empty()) {
      const bool by_pgn = decoder_->protocol() != pj_can_dbc::CanProtocol::kRaw && frame.extended;
      const std::uint64_t key =
          by_pgn ? frameKey(pj_can_dbc::withoutPriority(frame.id), true) : frameKey(frame.id, frame.extended);
      auto it = decoded_topics_.find(key);
      if (it == decoded_topics_.end()) {
        const std::string message_name = decoder_->messageName(frame.id, frame.extended);
        const std::string topic_name = by_pgn ? pj_can_dbc::pgnTopicName(bus_, message_name, frame.id)
                                              : pj_can_dbc::canTopicName(bus_, message_name, frame.id);
        auto topic = writeHost().ensureTopic(topic_name);
        if (!topic) {
          return;
        }
        it = decoded_topics_.emplace(key, *topic).first;
      }
      (void)writeHost().appendRecord(it->second, PJ::Timestamp{record_ns}, row_builder_.build(signals));
      return;
    }

    if (!raw_frames_ || fast_packet) {
      return;  // a fast packet's frames are no message on their own
    }
    const std::uint64_t key = frameKey(frame.id, frame.extended);
    auto it = raw_topics_.find(key);
    if (it == raw_topics_.end()) {
      auto topic = writeHost().ensureTopic(pj_can_dbc::canTopicName(bus_, std::string(), frame.id));
      if (!topic) {
        return;
      }
      it = raw_topics_.emplace(key, *topic).first;
    }
    row_fields_.clear();
    for (std::size_t i = 0; i < frame.data.size(); ++i) {
      row_fields_.push_back({.name = byte_field_names_[i], .value = static_cast<std::int64_t>(frame.data[i])});
    }
    (void)writeHost().appendRecord(
        it->second, PJ::Timestamp{ts_ns},
        PJ::Span<const PJ::sdk::NamedFieldValue>(row_fields_.data(), row_fields_.size()));
  }

  cansub::CansubDialog dialog_;
  const std::chrono::milliseconds retry_delay_;
  PJ::WebSocket::SourceConnection connection_;

  // Per start, poll thread only.
  std::string phy_json_;
  std::string channel_key_;
  Step step_ = Step::kIdle;
  std::unique_ptr<cansub::RestCall> call_;
  std::chrono::steady_clock::time_point retry_at_{};
  bool opened_ = false;
  bool busy_reported_ = false;
  std::string bus_;
  std::optional<pj_can_dbc::CanDecoder> decoder_;
  bool raw_frames_ = true;
  cansub::FrameDecoder frame_decoder_;
  std::vector<cansub::CanFrame> frames_;
  std::optional<std::int64_t> anchor_ns_;
  bool clock_set_ = false;
  std::unordered_map<std::uint64_t, PJ::sdk::TopicHandle> decoded_topics_;
  std::unordered_map<std::uint64_t, PJ::sdk::TopicHandle> raw_topics_;
  pj_can_dbc::FastPacketAssembler fast_packets_;
  pj_can_dbc::SignalRowBuilder row_builder_;
  std::vector<PJ::sdk::NamedFieldValue> row_fields_;
  std::array<std::string, 64> byte_field_names_;
};

}  // namespace

// Namespaced dialog class: the static (WASM) build needs an unqualified getter name.
PJ_DIALOG_PLUGIN_NAMED(cansub::CansubDialog, CansubDialog, kCansubManifest)
PJ_DATA_SOURCE_PLUGIN(CansubSource, kCansubManifest)
