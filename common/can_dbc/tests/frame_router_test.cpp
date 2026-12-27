#include <gtest/gtest.h>

#include <cstdint>
#include <pj_base/sdk/plugin_data_api.hpp>
#include <pj_can_dbc/can_decoder.hpp>
#include <pj_can_dbc/dictionary_loader.hpp>
#include <pj_can_dbc/frame_router.hpp>
#include <string>
#include <type_traits>
#include <vector>

#include "source_import_harness.hpp"

namespace {

using pj_can_dbc::CanDecoder;
using pj_can_dbc::CanFrameRouter;
using pj_can_dbc::testing::ScratchDir;
using pj_can_dbc::testing::detail::CaptureHost;

// The router caches a pointer into its own bus map, so it must stay where it was constructed.
static_assert(!std::is_copy_constructible_v<CanFrameRouter> && !std::is_copy_assignable_v<CanFrameRouter>);
static_assert(!std::is_move_constructible_v<CanFrameRouter> && !std::is_move_assignable_v<CanFrameRouter>);

constexpr std::uint32_t kEngineId = 256;  // writeEngineDbc(): BO_ 256 Engine, 16-bit Speed
constexpr int kEngineDlc = 8;

/// A CAN decoder holding the shared one-message test DBC (id 256 "Engine").
class FrameRouterTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto dbc = scratch_.root() / "vehicle.dbc";
    pj_can_dbc::testing::writeEngineDbc(dbc, "Engine", kEngineDlc);
    std::string warnings;
    const auto status = pj_can_dbc::loadDictionary(decoder_, pj_can_dbc::testing::generic(dbc), warnings);
    ASSERT_TRUE(status) << status.error();
  }

  void route(CanFrameRouter& router, std::string_view bus, std::uint32_t id, std::size_t size) {
    router.route(host_view_, bus, id, false, std::vector<std::uint8_t>(size, 0x11), 1000);
  }

  ScratchDir scratch_;
  CanDecoder decoder_;
  CaptureHost host_;
  PJ::sdk::SourceWriteHostView host_view_{host_.writeHost()};
};

TEST_F(FrameRouterTest, RawFallbackCoversCanFdPayload) {
  CanFrameRouter router(true);
  router.setDecoder("can0", nullptr);
  route(router, "can0", 0x123, 64);

  EXPECT_EQ(host_.rows["CAN/can0/0x123"], 1u);
  EXPECT_EQ(host_.last_field_count["CAN/can0/0x123"], 64u);  // byte0..byte63
  EXPECT_EQ(router.counts().no_dictionary, 1u);
  EXPECT_EQ(router.counts().decoded, 0u);
}

TEST_F(FrameRouterTest, RawFallbackTruncatesAtKMaxRawBytes) {
  CanFrameRouter router(true);
  router.setDecoder("can0", nullptr);
  route(router, "can0", 0x123, CanFrameRouter::kMaxRawBytes + 1);

  EXPECT_EQ(host_.rows["CAN/can0/0x123"], 1u);
  EXPECT_EQ(host_.last_field_count["CAN/can0/0x123"], CanFrameRouter::kMaxRawBytes);
}

TEST_F(FrameRouterTest, CountsDecodedUnmatchedAndUndecodable) {
  CanFrameRouter router(true);
  router.setDecoder("can0", &decoder_);

  route(router, "can0", kEngineId, kEngineDlc);
  EXPECT_EQ(router.counts().decoded, 1u);
  EXPECT_EQ(router.counts().decoded_topics, 1u);
  EXPECT_EQ(host_.rows["CAN/can0/Engine"], 1u);

  route(router, "can0", 0x7FF, 8);
  EXPECT_EQ(router.counts().unmatched, 1u);
  EXPECT_EQ(host_.rows["CAN/can0/0x7FF"], 1u);

  route(router, "can0", kEngineId, 1);  // 16-bit Speed does not fit in one byte
  EXPECT_EQ(router.counts().undecodable, 1u);
  EXPECT_EQ(host_.rows["CAN/can0/0x100"], 1u);

  EXPECT_EQ(router.counts().decoded, 1u);
  EXPECT_EQ(router.counts().no_dictionary, 0u);
}

TEST_F(FrameRouterTest, RawOffPublishesNothingForUnmatched) {
  CanFrameRouter router(false);
  router.setDecoder("can0", &decoder_);
  route(router, "can0", 0x7FF, 8);

  EXPECT_EQ(router.counts().unmatched, 1u);
  EXPECT_TRUE(host_.topic_names.empty());
}

TEST_F(FrameRouterTest, ReplacingDecoderRenamesDecodedTopic) {
  const auto dbc_text = [](const char* name) {
    return std::string("VERSION \"1.0.0\"\n\nNS_ :\n\nBS_:\n\nBU_: ECU\n\nBO_ 256 ") + name +
           ": 8 ECU\n SG_ Speed : 0|16@1+ (0.1,0) [0|6553.5] \"km/h\" ECU\n";
  };
  CanDecoder old_dictionary;
  CanDecoder new_dictionary;
  ASSERT_TRUE(old_dictionary.loadDbcString(dbc_text("OldEngine")));
  ASSERT_TRUE(new_dictionary.loadDbcString(dbc_text("NewEngine")));

  CanFrameRouter router(true);
  router.setDecoder("can0", &old_dictionary);
  route(router, "can0", kEngineId, kEngineDlc);
  EXPECT_EQ(host_.rows["CAN/can0/OldEngine"], 1u);

  router.setDecoder("can0", &new_dictionary);
  route(router, "can0", kEngineId, kEngineDlc);
  EXPECT_EQ(host_.rows["CAN/can0/NewEngine"], 1u);
  EXPECT_EQ(host_.rows["CAN/can0/OldEngine"], 1u);
  EXPECT_EQ(router.counts().decoded, 2u);
  EXPECT_EQ(router.counts().decoded_topics, 2u);
}

TEST_F(FrameRouterTest, DecoderIsResolvedPerBusWhenBusChanges) {
  CanFrameRouter router(true);
  router.setDecoder("can0", &decoder_);
  router.setDecoder("can1", nullptr);

  // Alternating buses: the cached bucket must follow the bus on every change.
  route(router, "can0", kEngineId, kEngineDlc);
  route(router, "can1", kEngineId, kEngineDlc);
  route(router, "can0", kEngineId, kEngineDlc);
  route(router, "can2", kEngineId, kEngineDlc);  // never configured: no dictionary

  EXPECT_EQ(router.counts().decoded, 2u);
  EXPECT_EQ(router.counts().decoded_topics, 1u);
  EXPECT_EQ(router.counts().no_dictionary, 2u);
  EXPECT_EQ(host_.rows["CAN/can0/Engine"], 2u);
  EXPECT_EQ(host_.rows["CAN/can1/0x100"], 1u);
  EXPECT_EQ(host_.rows["CAN/can2/0x100"], 1u);
}

}  // namespace

// J1939 / NMEA 2000 routing. Ids are written with priority 2 or 3 and source 0xFE, as DBC exporters do:
//  - VesselHeading, PGN 127250 (PDU2), 8 bytes.
//  - ISORequest, PGN 59904 (PDU1), 3 bytes.
//  - PositionLike, PGN 129029 (PDU2), 20 bytes: an NMEA 2000 fast packet.
const char* const kPgnDbc = R"DBC(VERSION ""

NS_ :

BS_:

BU_: ECU

BO_ 2314277630 VesselHeading: 8 ECU
 SG_ SID : 0|8@1+ (1,0) [0|255] "" ECU
 SG_ Heading : 8|16@1+ (0.0001,0) [0|6.5535] "rad" ECU

BO_ 2565537790 ISORequest: 3 ECU
 SG_ RequestedPGN : 0|24@1+ (1,0) [0|16777215] "" ECU

BO_ 2381841918 PositionLike: 20 ECU
 SG_ SID : 0|8@1+ (1,0) [0|255] "" ECU
 SG_ Tail : 136|16@1+ (1,0) [0|65535] "" ECU
)DBC";

class PgnRouterTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto status = decoder_.loadDbcString(kPgnDbc);
    ASSERT_TRUE(status) << status.error();
  }

  void route(CanFrameRouter& router, std::uint32_t id, std::vector<std::uint8_t> data, std::int64_t ts_ns) {
    router.route(host_view_, "can0", id, true, data, ts_ns);
  }

  /// The three frames of one 20-byte PositionLike fast packet (sequence counter 1) from `id`.
  static std::vector<std::vector<std::uint8_t>> positionFrames() {
    return {
        {0x20, 20, 0x07, 1, 2, 3, 4, 5},         // frame 0: length 20, payload bytes 0..5 (SID = 7)
        {0x21, 6, 7, 8, 9, 10, 11, 12},          // frame 1: payload bytes 6..12
        {0x22, 13, 14, 15, 16, 17, 0x34, 0x12},  // frame 2: payload bytes 13..19 (Tail = 0x1234)
    };
  }

  CanDecoder decoder_;
  CaptureHost host_;
  PJ::sdk::SourceWriteHostView host_view_{host_.writeHost()};
};

TEST_F(PgnRouterTest, OneTopicPerSourceAndPriorityDoesNotSplitIt) {
  decoder_.setProtocol(pj_can_dbc::CanProtocol::kJ1939);
  CanFrameRouter router(true);
  router.setDecoder("can0", &decoder_);
  const std::vector<std::uint8_t> heading = {1, 0x10, 0x27, 0, 0, 0, 0, 0};
  route(router, 0x09F11210, heading, 1000);  // priority 2, source 0x10
  route(router, 0x0DF11210, heading, 2000);  // priority 3, same source: same topic
  route(router, 0x09F11220, heading, 3000);  // source 0x20: its own topic

  EXPECT_EQ(host_.rows["CAN/can0/VesselHeading/0x10"], 2u);
  EXPECT_EQ(host_.rows["CAN/can0/VesselHeading/0x20"], 1u);
  EXPECT_EQ(router.counts().decoded, 3u);
  EXPECT_EQ(router.counts().decoded_topics, 2u);
}

TEST_F(PgnRouterTest, Pdu1TopicNamesTheDestination) {
  decoder_.setProtocol(pj_can_dbc::CanProtocol::kJ1939);
  CanFrameRouter router(true);
  router.setDecoder("can0", &decoder_);
  route(router, 0x18EA2310, {0x00, 0xEE, 0x00}, 1000);  // PGN 59904 from 0x10 to 0x23

  EXPECT_EQ(host_.rows["CAN/can0/ISORequest/0x10/0x23"], 1u);
}

TEST_F(PgnRouterTest, FastPacketIsOneRowAtItsFirstFrameTime) {
  decoder_.setProtocol(pj_can_dbc::CanProtocol::kNmea2000);
  CanFrameRouter router(true);
  router.setDecoder("can0", &decoder_);
  const auto frames = positionFrames();
  route(router, 0x0DF80510, frames[0], 1000);
  route(router, 0x0DF80510, frames[1], 2000);
  route(router, 0x0DF80510, frames[2], 3000);

  ASSERT_EQ(host_.rows["CAN/can0/PositionLike/0x10"], 1u);
  EXPECT_EQ(host_.timestamps["CAN/can0/PositionLike/0x10"], std::vector<std::int64_t>{1000});
  EXPECT_EQ(router.counts().decoded, 1u);
  EXPECT_EQ(router.counts().fast_packet_messages, 1u);
  EXPECT_EQ(router.droppedFastPacketFrames(), 0u);
  // A fast packet's frames are no message on their own: no raw topic, even with the raw fallback on.
  EXPECT_EQ(host_.rows.size(), 1u);
}

TEST_F(PgnRouterTest, UnfinishedFastPacketCountsAsDroppedAlsoAfterADecoderChange) {
  decoder_.setProtocol(pj_can_dbc::CanProtocol::kNmea2000);
  CanFrameRouter router(true);
  router.setDecoder("can0", &decoder_);
  const auto frames = positionFrames();
  route(router, 0x0DF80510, frames[0], 1000);
  route(router, 0x0DF80510, frames[1], 2000);

  EXPECT_TRUE(host_.rows.empty());
  EXPECT_EQ(router.droppedFastPacketFrames(), 2u);  // still pending: lost if the input ends here
  router.setDecoder("can0", &decoder_);
  EXPECT_EQ(router.droppedFastPacketFrames(), 2u);  // dropped by the replacement
  route(router, 0x0DF80510, frames[2], 3000);       // continues no message any more
  EXPECT_EQ(router.droppedFastPacketFrames(), 3u);
  EXPECT_TRUE(host_.rows.empty());
}

TEST_F(PgnRouterTest, RawProtocolMatchesTheExactIdOnly) {
  CanFrameRouter router(true);
  router.setDecoder("can0", &decoder_);  // kRaw: the DBC's ids carry source 0xFE
  route(router, 0x09F11210, {1, 0x10, 0x27, 0, 0, 0, 0, 0}, 1000);

  EXPECT_EQ(router.counts().unmatched, 1u);
  EXPECT_EQ(host_.rows["CAN/can0/0x9F11210"], 1u);
}

TEST_F(PgnRouterTest, NotAvailableValuesAreLeftOutAndAnAllMissingMessageGetsNoRow) {
  decoder_.setProtocol(pj_can_dbc::CanProtocol::kNmea2000);
  CanFrameRouter router(true);
  router.setDecoder("can0", &decoder_);
  route(router, 0x09F11210, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 1000);  // SID and Heading missing
  EXPECT_TRUE(host_.rows.empty());                                                    // no row, no topic
  EXPECT_EQ(router.counts().decoded, 1u);
  EXPECT_EQ(router.counts().not_available_values, 2u);

  route(router, 0x09F11210, {0xFF, 0x10, 0x27, 0, 0, 0, 0, 0}, 2000);  // SID missing, Heading = 1 rad
  EXPECT_EQ(host_.rows["CAN/can0/VesselHeading/0x10"], 1u);
  EXPECT_EQ(host_.last_field_count["CAN/can0/VesselHeading/0x10"], 1u);  // Heading only
  EXPECT_EQ(router.counts().not_available_values, 3u);
}
