#include "cansub_frame_decoder.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>

// The SDK's protocol header is C without C++ guards; it also defines MIN/MAX/ARRAY_SIZE, so it is
// included in this translation unit only.
extern "C" {
#include "cansub_protocol.h"
}

namespace cansub {

namespace {

/// net_buf_simple counts in 16 bits.
constexpr std::size_t kMaxWindow = std::numeric_limits<std::uint16_t>::max();

void appendFrame(cansub_frame* msg, void* user_data) {
  auto& out = *static_cast<std::vector<CanFrame>*>(user_data);
  CanFrame frame;
  frame.timestamp_us = msg->timestamp_us;
  frame.id = msg->arbitration_id;
  frame.extended = (msg->flags & CANSUB_FRAME_FLAG_IDE) != 0;
  frame.fd = (msg->flags & CANSUB_FRAME_FLAG_FDF) != 0;
  frame.brs = (msg->flags & CANSUB_FRAME_FLAG_BRS) != 0;
  frame.rtr = (msg->flags & CANSUB_FRAME_FLAG_RTR) != 0;
  frame.tx = (msg->flags & CANSUB_FRAME_FLAG_TX) != 0;
  frame.error = (msg->flags & CANSUB_FRAME_FLAG_ERROR) != 0;
  if (frame.error) {
    frame.data.assign(msg->data, msg->data + 1);
  } else if (!frame.rtr) {
    const std::size_t length = can_dlc_to_bytes_safe(frame.fd, msg->dlc);
    frame.data.assign(msg->data, msg->data + length);
  }
  out.push_back(std::move(frame));
}

}  // namespace

void FrameDecoder::feed(std::string_view bytes, std::vector<CanFrame>& out) {
  pending_.insert(pending_.end(), bytes.begin(), bytes.end());
  while (!pending_.empty()) {
    const std::size_t window = std::min(pending_.size(), kMaxWindow);
    net_buf_simple buffer;
    net_buf_simple_init_with_data(&buffer, pending_.data(), window);
    // Consumes every complete frame (and junk before a frame start); a bad CRC drops that frame.
    (void)cansub_protocol_decode(&buffer, &appendFrame, &out);
    const std::size_t consumed = window - buffer.len;
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(consumed));
    if (consumed == 0) {
      if (window == kMaxWindow) {
        pending_.clear();  // no frame end in the largest window the decoder takes: not a stream
      }
      return;
    }
  }
}

}  // namespace cansub
