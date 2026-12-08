#pragma once

/// @file websocket_client.hpp
/// @brief WebSocket client transport shared by the streaming plugins (PlotJuggler Bridge,
///  Foxglove Bridge): one non-blocking contract with a backend per platform, chosen by which
///  source file the build compiles.
///
///  - websocket_client_native.cpp: IXWebSocket; events arrive on IXWebSocket's own thread.
///  - websocket_client_wasm.cpp: <emscripten/websocket.h>; the browser socket, its callbacks
///    and every send/close/delete run on the main runtime thread.
///
///  Either way, start() only begins connecting, and every outcome reaches the owner as an owned
///  event in an EventQueue that the owner drains from its own (poll or dialog-tick) thread.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <pj_base/expected.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace PJ::WebSocket {

/// One transport event. Owns its bytes: the transport's own buffer is gone by the time the owner
/// drains the event.
struct Event {
  enum class Type { kOpen, kText, kBinary, kClosed, kError };

  Type type = Type::kText;
  /// Frame bytes for kText/kBinary; a human-readable reason (possibly empty) for kClosed/kError.
  std::string payload;
  /// When the transport queued it (stamped by EventQueue::push), so an open that arrived after a
  /// connect deadline is told apart from a timely one the owner applies late.
  std::chrono::steady_clock::time_point arrived{};
};

/// Bounded FIFO from a transport's callback thread to the thread that owns the connection.
///
/// Overflow policy: pending data frames (kBinary) are capped at `max_bytes` of payload plus a
/// fixed per-frame overhead. Past the cap the OLDEST pending data frames are dropped and counted
/// in dropped(); the newest frame is always kept. Control events (open, text, close, error) are
/// never dropped and do not count against the cap: they are small and carry protocol state. So a
/// protocol carried over it must make every binary frame droppable on its own (a dropped one
/// leaves a gap in the plots, never a broken stream) and send what has to arrive as text. PJRB
/// data frames and Foxglove message data qualify; the other Foxglove binary frames (time,
/// service and asset responses) are ignored by its consumer anyway.
///
/// The cap bounds ONE queue's backlog. An owner that drains everything at once (SourceConnection
/// does) holds the drained batch while the transport refills the queue, so a connection's inbound
/// data can peak at about twice max_bytes before the owner's own consumers see it.
///
/// close() discards pending events and turns every later push() into a no-op: that is how a
/// transport drops callbacks that land after stop().
class EventQueue {
 public:
#ifdef __EMSCRIPTEN__
  /// The wasm32 heap is shared with the whole app and cannot exceed 4 GiB.
  static constexpr size_t kDefaultMaxBytes = size_t{64} * 1024 * 1024;
#else
  static constexpr size_t kDefaultMaxBytes = size_t{512} * 1024 * 1024;
#endif

  /// Data frames discarded by the overflow policy since construction.
  struct DropCount {
    uint64_t frames = 0;
    uint64_t bytes = 0;
  };

  explicit EventQueue(size_t max_bytes = kDefaultMaxBytes) : max_bytes_(max_bytes) {}

  /// [transport thread]
  void push(Event event) {
    event.arrived = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_) {
      return;
    }
    const bool data = event.type == Event::Type::kBinary;
    if (data) {
      queued_data_bytes_ += cost(event);
    }
    events_.push_back(std::move(event));
    if (data) {
      dropOldestDataPastBudget();
    }
  }

  /// [owner thread] Everything pending, in arrival order.
  [[nodiscard]] std::deque<Event> drain() {
    std::deque<Event> pending;
    std::lock_guard<std::mutex> lock(mutex_);
    pending.swap(events_);
    queued_data_bytes_ = 0;
    return pending;
  }

  void close() {
    std::deque<Event> discarded;  // freed after the lock: it may hold the whole cap
    std::lock_guard<std::mutex> lock(mutex_);
    closed_ = true;
    discarded.swap(events_);
    queued_data_bytes_ = 0;
  }

  [[nodiscard]] DropCount dropped() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dropped_;
  }

 private:
  /// Charged per data frame so a flood of tiny frames is bounded too.
  static constexpr size_t kFrameOverheadBytes = 64;

  [[nodiscard]] static size_t cost(const Event& event) {
    return event.payload.size() + kFrameOverheadBytes;
  }

  /// Called with the lock held, right after a data frame was appended.
  void dropOldestDataPastBudget() {
    auto candidate = events_.begin();
    while (queued_data_bytes_ > max_bytes_) {
      const auto newest = std::prev(events_.end());
      candidate =
          std::find_if(candidate, newest, [](const Event& event) { return event.type == Event::Type::kBinary; });
      if (candidate == newest) {
        return;  // only the newest frame is left: keep it even when it alone exceeds the cap
      }
      queued_data_bytes_ -= cost(*candidate);
      ++dropped_.frames;
      dropped_.bytes += candidate->payload.size();
      candidate = events_.erase(candidate);
    }
  }

  const size_t max_bytes_;
  mutable std::mutex mutex_;
  std::deque<Event> events_;
  size_t queued_data_bytes_ = 0;
  bool closed_ = false;
  DropCount dropped_;
};

/// Where a Client delivers its events. Shared, so callbacks still queued on another
/// thread can outlive the owner's stop() safely.
using EventSink = std::shared_ptr<EventQueue>;

/// [native backend] The first of `candidates` that exists, else "SYSTEM" (IXWebSocket's default,
/// which its mbedTLS build can read only on Windows): the CA bundle wss:// is verified against.
[[nodiscard]] std::string firstExistingCaFile(const std::vector<std::string>& candidates);

/// Per-connection settings of a Client beyond its URL.
struct ClientOptions {
  /// PEM certificate(s) that verify a wss:// server instead of the system store, for a device
  /// with its own root CA. The browser backend ignores it: the browser verifies against its own
  /// store, so there the user installs that root.
  std::string ca_pem;
};

/// Empty when `options` can be used, else what is wrong with them. Checked by the dialog and the
/// source up front, on every backend, so a setting the native backend cannot use is reported
/// before the first attempt instead of failing each reconnect.
[[nodiscard]] inline std::string clientOptionsError(const ClientOptions& options) {
  // IXWebSocket takes a caFile holding this marker as the PEM itself and anything else as a
  // path; the native test checks this agrees with ix::SocketTLSOptions::isUsingInMemoryCAs().
  if (!options.ca_pem.empty() && options.ca_pem.find("-----BEGIN CERTIFICATE-----") == std::string::npos) {
    return "ca_pem holds no PEM certificate";
  }
  return {};
}

/// WebSocket client with the same contract on every backend:
///  - start() returns before the connection completes; open, frames, close and errors arrive
///    later in the sink. Call it once per object.
///  - sendText(), isOpen() and stop() may be called from any thread; none of them waits for the
///    browser main thread, which may itself be joining the caller.
///  - stop() is idempotent and closes the sink first, so callbacks that land late are dropped.
class Client {
 public:
  /// Backend-defined connection state, shared with callbacks that may outlive stop().
  struct State;

  Client() = default;
  ~Client() {
    stop();
  }
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;

  /// Begins connecting to `url` (ws:// or wss://, any path), offering `subprotocols` in order
  /// (none: no Sec-WebSocket-Protocol header) and letting the server pick one. Fails when the
  /// attempt cannot even be scheduled, or (native backend) when clientOptionsError() rejects
  /// `options`; a refused or unreachable server is reported as a kError/kClosed event.
  [[nodiscard]] PJ::Status start(
      std::string url, EventSink sink, std::vector<std::string> subprotocols = {}, ClientOptions options = {});

  /// Sends a text frame when open; otherwise the frame is dropped.
  void sendText(std::string text);

  /// As far as the calling thread can tell; may run ahead of the kOpen/kClosed events not yet drained.
  [[nodiscard]] bool isOpen() const;

  /// The native backend joins IXWebSocket's own thread; the browser backend queues close and
  /// delete on the main runtime thread and returns.
  void stop();

 private:
  std::shared_ptr<State> state_;
};

/// A live connection handed from a dialog to its source on OK: the socket and the queue its
/// events land in, events not yet drained included, and what it was dialled with, so the source
/// re-dials the same way.
struct Handoff {
  std::unique_ptr<Client> socket;
  EventSink events;
  std::string url;
  std::vector<std::string> subprotocols;
  ClientOptions client{};
};

/// [owner thread] Throttles the warning that the owner fell behind and the queue dropped data
/// frames: the first drop is reported at once, later ones at most once per kInterval, each time
/// with the running total since the queue was created. Assign {} to start over for a new queue.
class DropWarning {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::seconds kInterval{5};

  /// [called every poll] The warning to report now, if any. `stream` names what fell behind,
  /// e.g. "PJ bridge stream at ws://robot:9090".
  [[nodiscard]] std::optional<std::string> check(const EventQueue& queue, std::string_view stream) {
    return check(queue, stream, [] { return Clock::now(); });
  }

  /// check() with a test clock.
  template <typename Now>
  [[nodiscard]] std::optional<std::string> check(const EventQueue& queue, std::string_view stream, Now now_fn) {
    const auto dropped = queue.dropped();
    if (dropped.frames == reported_frames_) {
      return std::nullopt;  // the common case: no clock read, no string built
    }
    const Clock::time_point now = now_fn();
    if (reported_frames_ > 0 && now - last_warning_ < kInterval) {
      return std::nullopt;
    }
    reported_frames_ = dropped.frames;
    last_warning_ = now;
    char mebibytes[32];
    std::snprintf(mebibytes, sizeof(mebibytes), "%.1f", static_cast<double>(dropped.bytes) / (1024.0 * 1024.0));
    return "PlotJuggler fell behind the " + std::string(stream) + " and dropped the oldest " +
           std::to_string(dropped.frames) + " data frames (" + mebibytes +
           " MiB) so far; the plots have gaps where they were.";
  }

 private:
  uint64_t reported_frames_ = 0;
  Clock::time_point last_warning_{};
};

}  // namespace PJ::WebSocket
