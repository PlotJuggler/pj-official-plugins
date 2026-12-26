// SPDX-License-Identifier: MIT
#pragma once

#include <gtest/gtest.h>

#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "chunk.hpp"

namespace pj_rerun {

/// The components of an entity, each in a row of its own. `Derived` converts them.
template <typename Derived>
class Logged {
 public:
  /// Instances of `size` numbers each; plain numbers when it is 1.
  template <typename Builder = arrow::FloatBuilder, typename Value = typename Builder::value_type>
  Derived& add(const std::string& name, int32_t size, const std::vector<Value>& numbers) {
    auto items = std::make_shared<Builder>();
    std::shared_ptr<arrow::ArrayBuilder> instances = items;
    if (size > 1) {
      instances = std::make_shared<arrow::FixedSizeListBuilder>(arrow::default_memory_pool(), items, size);
    }
    arrow::ListBuilder rows(arrow::default_memory_pool(), instances);
    EXPECT_TRUE(rows.Append().ok());
    for (size_t i = 0; i < numbers.size(); ++i) {
      if (size > 1 && i % static_cast<size_t>(size) == 0) {
        EXPECT_TRUE(static_cast<arrow::FixedSizeListBuilder&>(*instances).Append().ok());
      }
      EXPECT_TRUE(items->Append(numbers[i]).ok());
    }
    return add(name, rows);
  }

  Derived& addStrips(const std::string& name, const std::vector<std::vector<float>>& strips, int32_t size = 3) {
    auto items = std::make_shared<arrow::FloatBuilder>();
    auto points = std::make_shared<arrow::FixedSizeListBuilder>(arrow::default_memory_pool(), items, size);
    auto instances = std::make_shared<arrow::ListBuilder>(arrow::default_memory_pool(), points);
    arrow::ListBuilder rows(arrow::default_memory_pool(), instances);
    EXPECT_TRUE(rows.Append().ok());
    for (const auto& strip : strips) {
      EXPECT_TRUE(instances->Append().ok());
      for (size_t i = 0; i < strip.size(); ++i) {
        EXPECT_TRUE(i % static_cast<size_t>(size) != 0 || points->Append().ok());
        EXPECT_TRUE(items->Append(strip[i]).ok());
      }
    }
    return add(name, rows);
  }

  Derived& addBlob(const std::string& name, const std::string& bytes) {
    auto items = std::make_shared<arrow::UInt8Builder>();
    auto instances = std::make_shared<arrow::ListBuilder>(arrow::default_memory_pool(), items);
    arrow::ListBuilder rows(arrow::default_memory_pool(), instances);
    EXPECT_TRUE(rows.Append().ok());
    EXPECT_TRUE(instances->Append().ok());
    for (const char byte : bytes) {
      EXPECT_TRUE(items->Append(static_cast<uint8_t>(byte)).ok());
    }
    return add(name, rows);
  }

  [[nodiscard]] const ComponentRows& rows() const {
    return rows_;
  }

 private:
  Derived& add(const std::string& name, arrow::ListBuilder& rows) {
    columns_.push_back({name, "", std::static_pointer_cast<arrow::ListArray>(rows.Finish().ValueOrDie())});
    rows_[name] = {&columns_.back(), 0};
    return static_cast<Derived&>(*this);
  }

  std::deque<ComponentColumn> columns_;
  ComponentRows rows_;
};

}  // namespace pj_rerun
