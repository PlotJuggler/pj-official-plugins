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

TEST(QuaternionFieldMatch, UnrecognisedNamesFillInNameOrder) {
  auto r = qm::matchDropped(Items{"a/s1", "a/s2", "a/s3", "a/s4"}, qm::IndexOrder::kXyzw);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.by, qm::MatchBy::kPosition);
  EXPECT_EQ(r.fields[qm::kX], "a/s1");
  EXPECT_EQ(r.fields[qm::kW], "a/s4");

  auto wxyz = qm::matchDropped(Items{"a/s1", "a/s2", "a/s3", "a/s4"}, qm::IndexOrder::kWxyz);
  ASSERT_TRUE(wxyz.ok());
  EXPECT_EQ(wxyz.fields[qm::kW], "a/s1");
  EXPECT_EQ(wxyz.fields[qm::kZ], "a/s4");
}

TEST(QuaternionFieldMatch, MixedOrOutOfRangeNamesFallBackToNameOrder) {
  for (const auto& items : {Items{"a/x", "a/1"}, Items{"a/0", "a/7"}}) {
    auto r = qm::matchDropped(items, qm::IndexOrder::kXyzw);
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.by, qm::MatchBy::kPosition);
  }
}

TEST(QuaternionFieldMatch, TwoSeriesNamingTheSameComponentAreRejected) {
  EXPECT_FALSE(qm::matchDropped(Items{"imu1/x", "imu1/y", "imu2/x", "imu2/y"}, qm::IndexOrder::kXyzw).ok());
  EXPECT_FALSE(qm::matchDropped(Items{"a/q.00", "b/q.00"}, qm::IndexOrder::kWxyz).ok());
}

TEST(QuaternionFieldMatch, ComponentAfterASeparatorIsRecognised) {
  for (const auto& items :
       {Items{"o/quat_w", "o/quat_x", "o/quat_y", "o/quat_z"},
        Items{"o/orientation.w", "o/orientation.x", "o/orientation.y", "o/orientation.z"},
        // EuRoC ground truth CSV headers carry a unit annotation.
        Items{"gt/q_RS_w []", "gt/q_RS_x []", "gt/q_RS_y []", "gt/q_RS_z []"}}) {
    auto r = qm::matchDropped(items, qm::IndexOrder::kXyzw);
    ASSERT_TRUE(r.ok()) << items[0];
    EXPECT_EQ(r.by, qm::MatchBy::kName);
    EXPECT_EQ(r.fields[qm::kW], items[0]);
    EXPECT_EQ(r.fields[qm::kX], items[1]);
  }
  EXPECT_FALSE(qm::namedSlot("a/raw"));
  EXPECT_FALSE(qm::namedSlot("a/index"));
}

TEST(QuaternionFieldMatch, DataAndValueWrappersAreLookedThrough) {
  auto r = qm::matchDropped(Items{"q/w/data", "q/x/data", "q/y/data", "q/z/data"}, qm::IndexOrder::kXyzw);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.by, qm::MatchBy::kName);
  EXPECT_EQ(r.fields[qm::kX], "q/x/data");

  auto siblings = qm::siblingsOf("tf/qz/value");
  ASSERT_TRUE(siblings);
  EXPECT_EQ((*siblings)[qm::kW], "tf/qw/value");
}

TEST(QuaternionFieldMatch, IndexOfAnyStemIsRecognised) {
  auto r = qm::matchDropped(
      Items{"o/orientation[0]", "o/orientation[1]", "o/orientation[2]", "o/orientation[3]"}, qm::IndexOrder::kXyzw);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.by, qm::MatchBy::kIndex);
  EXPECT_EQ(r.fields[qm::kW], "o/orientation[3]");

  EXPECT_EQ(qm::componentOf("a/quat_2").index, 2u);
  EXPECT_EQ(qm::componentOf("a/q2").index, 2u);
  // Matrix cells are not quaternion components.
  EXPECT_FALSE(qm::componentOf("a/m[0][1]").index);
  EXPECT_FALSE(qm::componentOf("a/m_1_2").index);
}

TEST(QuaternionFieldMatch, IndexSiblingsCoverTheWholeArray) {
  // .02 fits a 0-based and a 1-based array; the caller keeps the one present in the data.
  const auto px4 = qm::indexSiblingsOf("vehicle_attitude_setpoint/q_d.02");
  ASSERT_EQ(px4.size(), 2u);
  EXPECT_EQ(
      px4[0], (Items{
                  "vehicle_attitude_setpoint/q_d.00", "vehicle_attitude_setpoint/q_d.01",
                  "vehicle_attitude_setpoint/q_d.02", "vehicle_attitude_setpoint/q_d.03"}));
  // PX4 stores w first: the siblings land like a drop of all four under the default wxyz.
  const auto r = qm::matchDropped(px4[0], qm::IndexOrder::kWxyz);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.fields[qm::kW], "vehicle_attitude_setpoint/q_d.00");
  EXPECT_EQ(r.fields[qm::kX], "vehicle_attitude_setpoint/q_d.01");

  EXPECT_EQ(qm::indexSiblingsOf("o/orientation[3]")[0][0], "o/orientation[0]");
  EXPECT_EQ(qm::indexSiblingsOf("q/0/value")[0][2], "q/2/value");

  // An index that fits both bases offers both, 0-based first; 4 only fits 1-based.
  const auto both = qm::indexSiblingsOf("mav/q2");
  ASSERT_EQ(both.size(), 2u);
  EXPECT_EQ(both[0].front(), "mav/q0");
  EXPECT_EQ(both[1].front(), "mav/q1");
  const auto one_based = qm::indexSiblingsOf("mav/q4");
  ASSERT_EQ(one_based.size(), 1u);
  EXPECT_EQ(one_based[0].back(), "mav/q4");

  EXPECT_TRUE(qm::indexSiblingsOf("a/x").empty());
  EXPECT_TRUE(qm::indexSiblingsOf("a/q.07").empty());
}

TEST(QuaternionFieldMatch, PositionFillUsesNaturalNameOrder) {
  // The host delivers a drop sorted as plain strings: c10 before c9.
  auto r = qm::matchDropped(Items{"t/c10", "t/c11", "t/c8", "t/c9"}, qm::IndexOrder::kXyzw);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.by, qm::MatchBy::kPosition);
  EXPECT_EQ(r.fields[qm::kX], "t/c8");
  EXPECT_EQ(r.fields[qm::kY], "t/c9");
  EXPECT_EQ(r.fields[qm::kZ], "t/c10");
  EXPECT_EQ(r.fields[qm::kW], "t/c11");
}

TEST(QuaternionFieldMatch, PartialPositionFillStartsAtTheTargetField) {
  auto r = qm::matchDropped(Items{"a/alpha", "a/beta"}, qm::IndexOrder::kXyzw, qm::kZ);
  ASSERT_TRUE(r.ok());
  EXPECT_TRUE(r.fields[qm::kX].empty());
  EXPECT_EQ(r.fields[qm::kZ], "a/alpha");
  EXPECT_EQ(r.fields[qm::kW], "a/beta");
}

TEST(QuaternionFieldMatch, OutputPrefixIsTheInputsCommonPath) {
  EXPECT_EQ(
      qm::outputPrefixFor({"imu/orientation/x", "imu/orientation/y", "imu/orientation/z", "imu/orientation/w"}),
      "imu/orientation/rpy/");
  EXPECT_EQ(qm::outputPrefixFor({"q/x/data", "q/y/data", "q/z/data", "q/w/data"}), "q/rpy/");
  EXPECT_EQ(qm::outputPrefixFor({"a/x", "", "", ""}), "a/rpy/");
  EXPECT_EQ(qm::outputPrefixFor({"x", "y", "z", "w"}), "rpy/");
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
