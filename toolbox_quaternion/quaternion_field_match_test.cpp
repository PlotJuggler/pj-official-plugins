#include "quaternion_field_match.hpp"

#include <gtest/gtest.h>

namespace qm = quaternion_match;

namespace {

TEST(QuaternionFieldMatch, NamedSlotAcceptsPlainAndQPrefixedNamesInAnyCase) {
  EXPECT_EQ(qm::namedSlot("x"), qm::kX);
  EXPECT_EQ(qm::namedSlot("qy"), qm::kY);
  EXPECT_EQ(qm::namedSlot("Z"), qm::kZ);
  EXPECT_EQ(qm::namedSlot("QW"), qm::kW);
  EXPECT_FALSE(qm::namedSlot("00"));
  EXPECT_FALSE(qm::namedSlot("alpha"));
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
