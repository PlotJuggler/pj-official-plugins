// SPDX-License-Identifier: MIT
#include "rrd_file.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>

#include "recording_index.hpp"

namespace pj_rerun {
namespace {

std::string readAll(const std::string& name) {
  std::ifstream in(std::string(RERUN_TEST_DATA_DIR) + "/" + name, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

/// A file with the given content, removed at the end of the test.
class TempFile {
 public:
  explicit TempFile(const std::string& content) {
    path_ = std::filesystem::temp_directory_path() /
            ("rrd_file_test_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + ".rrd");
    std::ofstream(path_, std::ios::binary) << content;
  }
  ~TempFile() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  [[nodiscard]] std::string path() const {
    return path_.string();
  }

 private:
  std::filesystem::path path_;
};

TEST(RrdFileTest, IntactFileHasNoDamage) {
  for (const char* name : {"scene_0.23.4.rrd", "scene_0.28.2.rrd", "scene_0.47.0.rrd"}) {
    const auto file = RrdFile::open(std::string(RERUN_TEST_DATA_DIR) + "/" + name);
    ASSERT_TRUE(file) << name << ": " << file.error();
    EXPECT_EQ((*file)->damage(), "") << name;
    EXPECT_FALSE((*file)->chunks().empty()) << name;
  }
}

TEST(RrdFileTest, RejectsOtherFiles) {
  const auto errorOf = [](const std::string& content) {
    const TempFile file(content);
    const auto opened = RrdFile::open(file.path());
    return opened ? std::string("opened") : opened.error();
  };
  EXPECT_NE(errorOf("").find("empty"), std::string::npos);
  EXPECT_NE(errorOf("PAR1 is something else").find("not a Rerun"), std::string::npos);
  EXPECT_NE(errorOf("RRF1" + std::string(20, '\0')).find("older than 0.23"), std::string::npos);
  EXPECT_NE(errorOf(std::string("RRF2\0\x16\0\0\1\2\0\0", 12)).find("0.22"), std::string::npos);
  EXPECT_FALSE(RrdFile::open("/nonexistent/file.rrd"));
}

// A recording still being written, or whose program crashed, ends anywhere.
TEST(RrdFileTest, TruncatedFileKeepsTheCompleteChunks) {
  const std::string content = readAll("scene_0.47.0.rrd");
  const TempFile file(content.substr(0, content.size() / 2));
  const auto index = buildIndex(file.path());
  ASSERT_TRUE(index) << index.error();
  ASSERT_EQ((*index)->problems.size(), 1U);
  EXPECT_NE((*index)->problems[0].find("truncated"), std::string::npos);
  ASSERT_EQ((*index)->recordings.size(), 1U);
  EXPECT_FALSE((*index)->recordings[0].entities.empty());
}

TEST(RrdFileTest, ConcatenatedFilesAreAllRead) {
  const TempFile file(readAll("scene_0.47.0.rrd") + readAll("second_0.47.0.rrd") + readAll("scene_0.23.4.rrd"));
  const auto index = buildIndex(file.path());
  ASSERT_TRUE(index) << index.error();
  EXPECT_TRUE((*index)->problems.empty());
  ASSERT_EQ((*index)->recordings.size(), 2U);
  EXPECT_EQ((*index)->recordings[0].id, "scene");
  EXPECT_EQ((*index)->recordings[1].id, "second");
}

// Whatever the bytes, reading ends with an error or partial data.
TEST(RrdFileTest, CorruptedFilesDoNotCrash) {
  std::mt19937 random(1);
  for (const char* name : {"scene_0.23.4.rrd", "scene_0.47.0.rrd"}) {
    const std::string intact = readAll(name);
    for (int round = 0; round < 60; ++round) {
      std::string content = intact;
      for (int i = 0; i < 20; ++i) {
        content[random() % content.size()] = static_cast<char>(random());
      }
      const TempFile file(content);
      const auto index = buildIndex(file.path());
      if (!index) {
        continue;
      }
      for (const auto& recording : (*index)->recordings) {
        for (const auto& [path, entity] : recording.entities) {
          (void)walkEntity(entity, *(*index)->reader, {}, 0, [](const RowView&) { return true; });
        }
      }
    }
  }
}

}  // namespace
}  // namespace pj_rerun
