#pragma once

// Synthetic CANsub WebSocket messages for the tests, in the layout the device sends:
//  - one HDLC frame per message: 0x7E, the CAN messages and the CRC-32 (IEEE, big endian) over them,
//    byte-stuffed (0x7E and 0x7D become 0x7D, byte ^ 0x20), 0x7E;
//  - one CAN message: a 48-bit big-endian timestamp (us since 2025-01-01), a flags byte (0x80 CAN FD,
//    0x40 RTR or BRS, 0x10 transmitted, DLC in the low nibble; 0b001xxxxx is an error frame with its
//    type in the low bits and nothing after it), a big-endian id of 2 bytes (standard) or 4 bytes
//    (extended, most significant bit set), then the payload.

#include <cstdint>
#include <string>
#include <vector>

namespace cansub_test {

/// 2025-01-01T00:00:00Z, the base the device counts its timestamps from.
inline constexpr std::uint64_t kTimeBaseUs = 1735689600ULL * 1000000ULL;

inline std::uint32_t crc32(const std::string& bytes) {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (const char c : bytes) {
    crc ^= static_cast<std::uint8_t>(c);
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
  }
  return ~crc;
}

inline std::uint8_t dlcOf(std::size_t length) {
  static constexpr std::size_t kFdLengths[] = {12, 16, 20, 24, 32, 48, 64};
  if (length <= 8) {
    return static_cast<std::uint8_t>(length);
  }
  std::uint8_t dlc = 9;
  for (const auto fd_length : kFdLengths) {
    if (length <= fd_length) {
      return dlc;
    }
    ++dlc;
  }
  return 15;
}

inline void appendBigEndian(std::string& out, std::uint64_t value, int bytes) {
  for (int i = bytes - 1; i >= 0; --i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 0xFFu));
  }
}

struct Message {
  std::uint64_t timestamp_us = 0;  ///< device time since kTimeBaseUs
  std::uint32_t id = 0;
  bool extended = false;
  bool fd = false;
  bool brs = false;
  bool rtr = false;
  std::vector<std::uint8_t> data;
};

inline std::string encode(const Message& message) {
  std::string out;
  appendBigEndian(out, message.timestamp_us, 6);
  std::uint8_t flags = message.rtr ? static_cast<std::uint8_t>(message.data.size()) : dlcOf(message.data.size());
  if (message.fd) {
    flags |= 0x80u;
    flags |= message.brs ? 0x40u : 0u;
  } else if (message.rtr) {
    flags |= 0x40u;
  }
  out.push_back(static_cast<char>(flags));
  if (message.extended) {
    appendBigEndian(out, message.id | 0x80000000u, 4);
  } else {
    appendBigEndian(out, message.id, 2);
  }
  if (!message.rtr) {
    out.append(message.data.begin(), message.data.end());
  }
  return out;
}

/// An error frame of `type` (0 bit, 1 ACK, 2 form, 3 stuff, 4 CRC error).
inline std::string encodeError(std::uint64_t timestamp_us, std::uint8_t type) {
  std::string out;
  appendBigEndian(out, timestamp_us, 6);
  out.push_back(static_cast<char>(0x20u | type));
  return out;
}

inline std::string hdlc(const std::string& messages) {
  std::string body = messages;
  appendBigEndian(body, crc32(messages), 4);
  std::string out(1, '\x7E');
  for (const char c : body) {
    if (c == '\x7E' || c == '\x7D') {
      out.push_back('\x7D');
      out.push_back(static_cast<char>(static_cast<std::uint8_t>(c) ^ 0x20u));
    } else {
      out.push_back(c);
    }
  }
  out.push_back('\x7E');
  return out;
}

inline std::string hdlc(const Message& message) {
  return hdlc(encode(message));
}

}  // namespace cansub_test
