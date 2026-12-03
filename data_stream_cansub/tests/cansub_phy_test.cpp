/**
 * @file cansub_phy_test.cpp
 * @brief The bit-rate presets against webCAN's: timings, snapping, and reading back timings other tools wrote.
 */

#include "cansub_phy.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>
#include <vector>

namespace {

using cansub::PhySelection;

/// [brp, seg1, seg2, sjw] of the nominal and the data phase of a PUT body.
std::vector<int> timings(const std::string& body) {
  const auto phy = nlohmann::json::parse(body);
  std::vector<int> out;
  for (const char* key : {"timing", "timing_data"}) {
    for (const char* field : {"brp", "seg1", "seg2", "sjw"}) {
      out.push_back(phy.at(key).at(field).get<int>());
    }
  }
  return out;
}

TEST(CansubPhyTest, TimingsEqualWebCans) {
  EXPECT_EQ(timings(cansub::phyJson({500000, 2000000, 8000})), (std::vector<int>{2, 63, 16, 4, 2, 15, 4, 4}));
  EXPECT_EQ(timings(cansub::phyJson({250000, 1000000, 8750})), (std::vector<int>{5, 55, 8, 4, 5, 13, 2, 2}));
  EXPECT_EQ(timings(cansub::phyJson({1000000, 5000000, 7500})), (std::vector<int>{1, 59, 20, 4, 1, 11, 4, 4}));
  EXPECT_EQ(timings(cansub::phyJson({83333, 1000000, 8000})), (std::vector<int>{4, 191, 48, 4, 4, 15, 4, 4}));
  EXPECT_EQ(timings(cansub::phyJson({666667, 4000000, 8000})), (std::vector<int>{1, 95, 24, 4, 1, 15, 4, 4}));
  EXPECT_EQ(timings(cansub::phyJson({50000, 1000000, 6250})), (std::vector<int>{5, 199, 120, 4, 5, 9, 6, 4}));
}

TEST(CansubPhyTest, BodyCarriesTheFlags) {
  const auto phy = nlohmann::json::parse(cansub::phyJson({.listen_only = true}));
  EXPECT_TRUE(phy.at("listen_only").get<bool>());
  EXPECT_TRUE(phy.at("auto_reset").get<bool>());
  EXPECT_FALSE(phy.at("error_frames").get<bool>());
  EXPECT_FALSE(phy.at("tx_ack_frames").get<bool>());
}

TEST(CansubPhyTest, ListsAndSnappingFollowWebCan) {
  EXPECT_EQ(cansub::nominalRates().size(), 11U);
  EXPECT_EQ(cansub::dataRates(50000), (std::vector<std::uint32_t>{1000000, 2000000}));
  // Each field snaps to the closest value its predecessors allow; a valid one is kept.
  EXPECT_EQ(cansub::resolve({500000, 2000000, 8000}), (PhySelection{500000, 2000000, 8000}));
  EXPECT_EQ(cansub::resolve({250000, 5000000, 8000}).sample_point, 7500);
  EXPECT_EQ(cansub::resolve({50000, 5000000, 8000}).data, 2000000U);
  EXPECT_EQ(cansub::resolve({33000, 8000000, 9500}), (PhySelection{50000, 2000000, 7500}));
}

TEST(CansubPhyTest, DeviceTimingsAreRecognisedByBitRateAndSamplePoint) {
  // 500 kbit/s and 1 Mbit/s at 80 % with another brp split and sjw than the preset (as python-can-cansub writes).
  const auto read = cansub::selectionFromPhyJson(
      R"({"listen_only":true,"timing":{"brp":1,"seg1":127,"seg2":32,"sjw":32},)"
      R"("timing_data":{"brp":2,"seg1":31,"seg2":8,"sjw":8}})");
  ASSERT_TRUE(read);
  EXPECT_EQ(*read, (PhySelection{500000, 1000000, 8000, true}));
  // Nominal at 81.25 %, data at 80 %: no preset, as both phases share one sample point.
  EXPECT_FALSE(
      cansub::selectionFromPhyJson(
          R"({"timing":{"brp":1,"seg1":129,"seg2":30,"sjw":4},"timing_data":{"brp":2,"seg1":31,"seg2":8,"sjw":8}})"));
  EXPECT_FALSE(cansub::selectionFromPhyJson("not json"));
}

TEST(CansubPhyTest, LabelsAsWebCan) {
  EXPECT_EQ(cansub::bitrateLabel(500000), "500 kbit/s");
  EXPECT_EQ(cansub::bitrateLabel(83333), "83.333 kbit/s");
  EXPECT_EQ(cansub::bitrateLabel(2000000), "2 Mbit/s");
  EXPECT_EQ(cansub::samplePointLabel(8750), "87.50%");
}

}  // namespace
