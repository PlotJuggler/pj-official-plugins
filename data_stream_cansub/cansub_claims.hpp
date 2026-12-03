#pragma once

// The CANsub channels the streams of this PlotJuggler hold. PlotJuggler starts every stream as a new instance and
// never restarts one, and the CANsub serves one client per channel: so a stream started on a channel another one
// holds takes it over (how a running stream gets a new bit rate). The older stream closes it and ends, its data
// staying loaded; the newer one dials once the CANsub has let the channel go.
// The streams also connect one at a time: IXWebSocket's mbedTLS is built without MBEDTLS_THREADING_C, and two TLS
// handshakes at once in one process fail ("error in handshake"), e.g. when a layout starts two channels together.

#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace cansub {

class ChannelClaims {
 public:
  using Clock = std::chrono::steady_clock;

  /// One per process: the dialog and every source share it.
  static ChannelClaims& instance() {
    static ChannelClaims claims;
    return claims;
  }

  /// Takes `key` ("<host>/<channel>") for `owner`; true when another stream held it.
  bool claim(const std::string& key, const void* owner) {
    std::lock_guard lock(mutex_);
    const auto it = claims_.find(key);
    const bool taken_over = it != claims_.end() && it->second.owner != owner;
    claims_[key] = {owner, taken_over ? std::nullopt : std::optional<Clock::time_point>(Clock::time_point{})};
    return taken_over;
  }

  [[nodiscard]] bool owns(const std::string& key, const void* owner) const {
    std::lock_guard lock(mutex_);
    const auto it = claims_.find(key);
    return it != claims_.end() && it->second.owner == owner;
  }

  /// Whether a stream holds `key`: the CANsub refuses PHY settings for it until that stream closes it.
  [[nodiscard]] bool held(const std::string& key) const {
    std::lock_guard lock(mutex_);
    return claims_.contains(key);
  }

  /// `owner` closed the channel: its claim goes, or the stream that took the channel over learns when it was let go.
  void release(const std::string& key, const void* owner) {
    std::lock_guard lock(mutex_);
    const auto it = claims_.find(key);
    if (it != claims_.end() && it->second.owner == owner) {
      claims_.erase(it);
    } else if (it != claims_.end() && !it->second.released) {
      it->second.released = Clock::now();
    }
  }

  /// Whether `owner` may make its connections now; it holds the turn until connected() or released.
  bool connecting(const void* owner) {
    std::lock_guard lock(mutex_);
    if (connecting_ == nullptr) {
      connecting_ = owner;
    }
    return connecting_ == owner;
  }

  void connected(const void* owner) {
    std::lock_guard lock(mutex_);
    if (connecting_ == owner) {
      connecting_ = nullptr;
    }
  }

  /// When the previous holder of `key` closed it, or nothing while it still has it open.
  [[nodiscard]] std::optional<Clock::time_point> released(const std::string& key) const {
    std::lock_guard lock(mutex_);
    const auto it = claims_.find(key);
    return it != claims_.end() ? it->second.released : std::nullopt;
  }

 private:
  struct Claim {
    const void* owner = nullptr;
    std::optional<Clock::time_point> released;
  };
  mutable std::mutex mutex_;
  std::map<std::string, Claim> claims_;
  const void* connecting_ = nullptr;
};

}  // namespace cansub
