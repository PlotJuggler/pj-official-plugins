/**
 * @file cansub_frame_decoder_test.cpp
 * @brief FrameDecoder (the C SDK's stream decoder behind a C++ interface) on synthetic streams:
 *  standard, extended, CAN FD, RTR and error frames, several frames per message, frames split
 *  across messages, byte stuffing and a CRC failure.
 */

#include "cansub_frame_decoder.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "cansub_wire.hpp"

namespace {

using cansub::CanFrame;
using cansub::FrameDecoder;
using cansub_test::hdlc;
using cansub_test::kTimeBaseUs;
using cansub_test::Message;

std::vector<CanFrame> decode(const std::string& bytes) {
  FrameDecoder decoder;
  std::vector<CanFrame> frames;
  decoder.feed(bytes, frames);
  return frames;
}

TEST(CansubFrameDecoderTest, StandardFrame) {
  const auto frames = decode(hdlc(Message{.timestamp_us = 1000, .id = 0x123, .data = {0xAA, 0xBB}}));
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].timestamp_us, kTimeBaseUs + 1000);
  EXPECT_EQ(frames[0].id, 0x123U);
  EXPECT_FALSE(frames[0].extended);
  EXPECT_FALSE(frames[0].fd);
  EXPECT_EQ(frames[0].data, (std::vector<std::uint8_t>{0xAA, 0xBB}));
}

TEST(CansubFrameDecoderTest, ExtendedCanFdFrameWith64Bytes) {
  std::vector<std::uint8_t> payload(64);
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(i);
  }
  const auto frames = decode(
      hdlc(Message{.timestamp_us = 5, .id = 0x18FEF100, .extended = true, .fd = true, .brs = true, .data = payload}));
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].id, 0x18FEF100U);
  EXPECT_TRUE(frames[0].extended);
  EXPECT_TRUE(frames[0].fd);
  EXPECT_TRUE(frames[0].brs);
  EXPECT_EQ(frames[0].data, payload);
}

TEST(CansubFrameDecoderTest, SeveralFramesInOneMessage) {
  const std::string messages = cansub_test::encode(Message{.timestamp_us = 1, .id = 0x100, .data = {1}}) +
                               cansub_test::encode(Message{.timestamp_us = 2, .id = 0x200, .data = {2, 2}});
  const auto frames = decode(hdlc(messages));
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[0].id, 0x100U);
  EXPECT_EQ(frames[1].id, 0x200U);
  EXPECT_EQ(frames[1].timestamp_us, kTimeBaseUs + 2);
}

TEST(CansubFrameDecoderTest, FrameSplitAcrossMessagesAndStuffedBytes) {
  // 0x7E and 0x7D in the payload are byte-stuffed on the wire.
  const std::string stream = hdlc(Message{.timestamp_us = 7, .id = 0x7E, .data = {0x7E, 0x7D, 0x00, 0x7E}}) +
                             hdlc(Message{.timestamp_us = 8, .id = 0x7D, .data = {0x01}});
  FrameDecoder decoder;
  std::vector<CanFrame> frames;
  for (const char byte : stream) {
    decoder.feed(std::string(1, byte), frames);
  }
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[0].id, 0x7EU);
  EXPECT_EQ(frames[0].data, (std::vector<std::uint8_t>{0x7E, 0x7D, 0x00, 0x7E}));
  EXPECT_EQ(frames[1].id, 0x7DU);
}

TEST(CansubFrameDecoderTest, FrameWithABadCrcIsDropped) {
  std::string corrupt = hdlc(Message{.timestamp_us = 1, .id = 0x100, .data = {1, 2, 3}});
  corrupt[corrupt.size() - 2] = static_cast<char>(corrupt[corrupt.size() - 2] ^ 0x01);
  const auto frames = decode(corrupt + hdlc(Message{.timestamp_us = 2, .id = 0x200, .data = {4}}));
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].id, 0x200U);
}

TEST(CansubFrameDecoderTest, ErrorAndRtrFrames) {
  const auto frames = decode(hdlc(
      cansub_test::encodeError(3, 1) +
      cansub_test::encode(Message{.timestamp_us = 4, .id = 0x321, .rtr = true, .data = {0, 0, 0, 0}})));
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_TRUE(frames[0].error);
  EXPECT_EQ(frames[0].data.size(), 1U);
  EXPECT_TRUE(frames[1].rtr);
  EXPECT_EQ(frames[1].id, 0x321U);
  EXPECT_TRUE(frames[1].data.empty());
}

TEST(CansubFrameDecoderTest, ResetForgetsAPartialFrame) {
  const std::string frame = hdlc(Message{.timestamp_us = 1, .id = 0x100, .data = {1}});
  FrameDecoder decoder;
  std::vector<CanFrame> frames;
  decoder.feed(frame.substr(0, 5), frames);
  decoder.reset();
  decoder.feed(frame, frames);
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].id, 0x100U);
}

}  // namespace
