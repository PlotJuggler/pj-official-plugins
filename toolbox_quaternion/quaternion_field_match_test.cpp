#include "quaternion_field_match.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace qm = quaternion_match;

namespace {

using Items = std::vector<std::string>;

TEST(QuaternionFieldMatch, NamedSlotAcceptsPlainAndQPrefixedNamesInAnyCase) {
  EXPECT_EQ(qm::namedSlot("x"), qm::kX);
  EXPECT_EQ(qm::namedSlot("qy"), qm::kY);
  EXPECT_EQ(qm::namedSlot("Z"), qm::kZ);
  EXPECT_EQ(qm::namedSlot("QW"), qm::kW);
  EXPECT_FALSE(qm::namedSlot("00"));
  EXPECT_FALSE(qm::namedSlot("alpha"));
}

TEST(QuaternionFieldMatch, NamedComponentsLandByNameWhateverTheDropOrder) {
  auto r = qm::matchDropped(Items{"q/w", "q/z", "q/x", "q/y"}, qm::IndexOrder::kXyzw);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.by, qm::MatchBy::kName);
  EXPECT_EQ(r.fields[qm::kX], "q/x");
  EXPECT_EQ(r.fields[qm::kY], "q/y");
  EXPECT_EQ(r.fields[qm::kZ], "q/z");
  EXPECT_EQ(r.fields[qm::kW], "q/w");
}

TEST(QuaternionFieldMatch, NamedComponentIgnoresIndexOrder) {
  auto r = qm::matchDropped(Items{"o/qx", "o/qy", "o/qz", "o/qw"}, qm::IndexOrder::kWxyz);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.fields[qm::kX], "o/qx");
  EXPECT_EQ(r.fields[qm::kW], "o/qw");
}

TEST(QuaternionFieldMatch, BareIndicesFollowXyzwOrder) {
  auto r = qm::matchDropped(Items{"a/0", "a/1", "a/2", "a/3"}, qm::IndexOrder::kXyzw);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.by, qm::MatchBy::kIndex);
  EXPECT_EQ(r.fields[qm::kX], "a/0");
  EXPECT_EQ(r.fields[qm::kY], "a/1");
  EXPECT_EQ(r.fields[qm::kZ], "a/2");
  EXPECT_EQ(r.fields[qm::kW], "a/3");
}

TEST(QuaternionFieldMatch, BareIndicesFollowWxyzOrderForPx4) {
  auto r = qm::matchDropped(
      Items{"vehicle_attitude/q/00", "vehicle_attitude/q/01", "vehicle_attitude/q/02", "vehicle_attitude/q/03"},
      qm::IndexOrder::kWxyz);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.by, qm::MatchBy::kIndex);
  EXPECT_EQ(r.fields[qm::kW], "vehicle_attitude/q/00");
  EXPECT_EQ(r.fields[qm::kX], "vehicle_attitude/q/01");
  EXPECT_EQ(r.fields[qm::kY], "vehicle_attitude/q/02");
  EXPECT_EQ(r.fields[qm::kZ], "vehicle_attitude/q/03");
}

TEST(QuaternionFieldMatch, OneBasedIndicesAreShifted) {
  auto r = qm::matchDropped(Items{"a/1", "a/2", "a/3", "a/4"}, qm::IndexOrder::kWxyz);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.fields[qm::kW], "a/1");
  EXPECT_EQ(r.fields[qm::kZ], "a/4");
}

TEST(QuaternionFieldMatch, BracketedAndPrefixedIndicesAreRecognised) {
  auto r = qm::matchDropped(Items{"a/q[0]", "a/q[1]", "a/q[2]", "a/q[3]"}, qm::IndexOrder::kXyzw);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.fields[qm::kX], "a/q[0]");
  EXPECT_EQ(r.fields[qm::kW], "a/q[3]");
}

TEST(QuaternionFieldMatch, DotSeparatedComponentsAreRecognised) {
  auto idx = qm::matchDropped(
      Items{"vehicle_attitude/q.00", "vehicle_attitude/q.01", "vehicle_attitude/q.02", "vehicle_attitude/q.03"},
      qm::IndexOrder::kWxyz);
  ASSERT_TRUE(idx.ok());
  EXPECT_EQ(idx.by, qm::MatchBy::kIndex);
  EXPECT_EQ(idx.fields[qm::kW], "vehicle_attitude/q.00");
  EXPECT_EQ(idx.fields[qm::kZ], "vehicle_attitude/q.03");

  auto named = qm::siblingsOf("pose.orientation.y");
  ASSERT_TRUE(named);
  EXPECT_EQ((*named)[qm::kX], "pose.orientation.x");
  EXPECT_EQ((*named)[qm::kW], "pose.orientation.w");
}

TEST(QuaternionFieldMatch, UnrecognisedNamesFillInDropOrder) {
  auto r = qm::matchDropped(Items{"a/alpha", "a/beta", "a/gamma", "a/delta"}, qm::IndexOrder::kXyzw);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.by, qm::MatchBy::kPosition);
  EXPECT_EQ(r.fields[qm::kX], "a/alpha");
  EXPECT_EQ(r.fields[qm::kW], "a/delta");

  auto wxyz = qm::matchDropped(Items{"a/alpha", "a/beta", "a/gamma", "a/delta"}, qm::IndexOrder::kWxyz);
  ASSERT_TRUE(wxyz.ok());
  EXPECT_EQ(wxyz.fields[qm::kW], "a/alpha");
  EXPECT_EQ(wxyz.fields[qm::kZ], "a/delta");
}

TEST(QuaternionFieldMatch, MixedOrDuplicateOrOutOfRangeNamesFallBackToDropOrder) {
  for (const auto& items : {Items{"a/x", "a/1"}, Items{"a/x", "b/x"}, Items{"a/0", "a/7"}}) {
    auto r = qm::matchDropped(items, qm::IndexOrder::kXyzw);
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.by, qm::MatchBy::kPosition);
    EXPECT_EQ(r.fields[qm::kX], items[0]);
    EXPECT_EQ(r.fields[qm::kY], items[1]);
  }
}

TEST(QuaternionFieldMatch, RejectsEmptyAndMoreThanFour) {
  EXPECT_FALSE(qm::matchDropped(Items{}, qm::IndexOrder::kXyzw).ok());
  EXPECT_FALSE(qm::matchDropped(Items{"a/0", "a/1", "a/2", "a/3", "a/4"}, qm::IndexOrder::kXyzw).ok());
}

TEST(QuaternionFieldMatch, PartialDropFillsOnlyTheSuppliedComponents) {
  auto r = qm::matchDropped(Items{"a/x", "a/w"}, qm::IndexOrder::kXyzw);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.fields[qm::kX], "a/x");
  EXPECT_TRUE(r.fields[qm::kY].empty());
  EXPECT_EQ(r.fields[qm::kW], "a/w");
}

TEST(QuaternionFieldMatch, SiblingsKeepTheDroppedNamesStyle) {
  auto plain = qm::siblingsOf("imu/orientation/y");
  ASSERT_TRUE(plain);
  EXPECT_EQ((*plain)[qm::kX], "imu/orientation/x");
  EXPECT_EQ((*plain)[qm::kW], "imu/orientation/w");

  auto prefixed = qm::siblingsOf("q/qz");
  ASSERT_TRUE(prefixed);
  EXPECT_EQ((*prefixed)[qm::kY], "q/qy");

  auto upper = qm::siblingsOf("q/W");
  ASSERT_TRUE(upper);
  EXPECT_EQ((*upper)[qm::kX], "q/X");

  EXPECT_FALSE(qm::siblingsOf("q/00"));
}

}  // namespace
