#pragma once

// The CANsub's WebSocket stream (wss://<host>/api/can/<channel>/ws) as CAN frames. The bytes are
// decoded by CSS Electronics' C SDK (cmake/cansub_protocol.cmake): 0x7E-delimited HDLC frames,
// byte-stuffed and CRC-32 checked, each carrying one or more CAN frames.

#include <cstdint>
#include <string_view>
#include <vector>

namespace cansub {

struct CanFrame {
  /// Device clock, microseconds since the Unix epoch. Until PTP or a client sets it, it counts from
  /// 2025-01-01 at power-up.
  std::uint64_t timestamp_us = 0;
  std::uint32_t id = 0;
  bool extended = false;
  bool fd = false;
  bool brs = false;
  bool rtr = false;
  /// Sent by the CANsub itself (transmit acknowledgement).
  bool tx = false;
  /// A bus error, not a frame: `id` is 0 and `data` holds the error type.
  bool error = false;
  /// The payload (up to 64 bytes for CAN FD); empty for RTR frames.
  std::vector<std::uint8_t> data;
};

class FrameDecoder {
 public:
  /// Decodes one WebSocket message and appends its CAN frames to `out`. A frame split across
  /// messages completes with the next one; a frame that fails its CRC is dropped.
  void feed(std::string_view bytes, std::vector<CanFrame>& out);

  /// Forgets a partial frame, e.g. after a reconnection.
  void reset() {
    pending_.clear();
  }

 private:
  std::vector<std::uint8_t> pending_;
};

}  // namespace cansub
