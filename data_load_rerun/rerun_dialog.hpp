// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <pj_plugins/sdk/dialog_plugin_typed.hpp>
#include <pj_plugins/sdk/widget_data.hpp>
#include <pj_utf8_path/utf8_path.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "recording_index.hpp"

namespace {

// Generated at configure time
#include "dialog_rerun_ui.hpp"
#include "rerun_manifest.hpp"

/// Picks the timeline that becomes the time axis: PlotJuggler has one, a Rerun recording several.
class RerunDialog : public PJ::DialogPluginTyped {
  using PJ::DialogPluginTyped::onValueChanged;

 public:
  static constexpr int kDefaultMaxArraySize = 100;

  [[nodiscard]] const std::string& filepath() const {
    return filepath_;
  }
  [[nodiscard]] int maxArraySize() const {
    return max_array_size_;
  }
  /// Null when the file could not be read; error() says why.
  [[nodiscard]] const std::shared_ptr<const pj_rerun::RecordingIndex>& index() const {
    return index_;
  }
  [[nodiscard]] const std::string& error() const {
    return error_;
  }
  /// The chosen timeline when the file has it, else the file's default; null when all data is static.
  [[nodiscard]] const pj_rerun::TimelineInfo* timeline() const {
    if (index_ == nullptr || index_->timelines.empty()) {
      return nullptr;
    }
    const auto* chosen = index_->timeline(timeline_);
    return chosen != nullptr ? chosen : &index_->timelines.front();
  }

  std::string manifest() const override {
    return kRerunManifest;
  }

  std::string ui_content() const override {
    return kDialogRerunUi;
  }

  std::string widget_data() override {
    PJ::WidgetData wd;
    std::vector<std::string> items;
    int current = 0;
    if (index_ != nullptr) {
      for (const auto& info : index_->timelines) {
        if (&info == timeline()) {
          current = static_cast<int>(items.size());
        }
        items.push_back(info.name + "  (" + describe(info.kind) + ", " + std::to_string(info.rows) + " rows)");
      }
    }
    wd.setItems("comboTimeline", items);
    wd.setCurrentIndex("comboTimeline", current);
    wd.setEnabled("comboTimeline", !items.empty());
    wd.setRange("spinMaxArray", 1, 9999);
    wd.setValue("spinMaxArray", max_array_size_);
    wd.setLabel("labelStatus", statusText());
    wd.setOkEnabled(index_ != nullptr);
    return wd.toJson();
  }

  bool onIndexChanged(std::string_view widget_name, int index) override {
    if (widget_name == "comboTimeline" && index_ != nullptr && index >= 0 &&
        static_cast<size_t>(index) < index_->timelines.size()) {
      timeline_ = index_->timelines[static_cast<size_t>(index)].name;
    }
    return false;
  }

  bool onValueChanged(std::string_view widget_name, int value) override {
    if (widget_name == "spinMaxArray") {
      max_array_size_ = std::max(1, value);
    }
    return false;
  }

  void onAccepted(std::string_view /*json*/) override {}
  void onRejected() override {}

  std::string saveConfig() const override {
    // "timeline_file": the host offers the last config for the next file, with only "filepath" replaced.
    return nlohmann::json{
        {"filepath", filepath_},
        {"timeline", timeline_},
        {"timeline_file", filepath_},
        {"max_array_size", max_array_size_}}
        .dump();
  }

  bool loadConfig(std::string_view config_json) override {
    const auto cfg = nlohmann::json::parse(config_json, nullptr, false);
    if (cfg.is_discarded() || !cfg.is_object()) {
      return false;
    }
    const auto text = [&](const char* key) {
      const auto it = cfg.find(key);
      return it != cfg.end() && it->is_string() ? it->get<std::string>() : std::string{};
    };
    const auto size = cfg.find("max_array_size");
    max_array_size_ =
        size != cfg.end() && size->is_number_integer() ? std::max(1, size->get<int>()) : kDefaultMaxArraySize;
    filepath_ = text("filepath");
    const std::string chosen_for = text("timeline_file");
    // A timeline chosen for another file is not this file's choice: every recording has "log_tick".
    timeline_ = chosen_for.empty() || chosen_for == filepath_ ? text("timeline") : std::string{};
    readFile();
    return true;
  }

 private:
  /// Size and modification time: tells whether the file changed since it was indexed.
  struct FileStamp {
    std::string path;
    std::uintmax_t size = 0;
    std::filesystem::file_time_type modified;
    bool operator==(const FileStamp&) const = default;
  };

  /// Indexing decodes the whole file, and the host loads the config again after the dialog closes: do it once.
  void readFile() {
    std::error_code ec;
    const auto path = PJ::utf8_path::pathFromUtf8(filepath_);
    FileStamp stamp{.path = filepath_, .size = std::filesystem::file_size(path, ec), .modified = {}};
    stamp.modified = std::filesystem::last_write_time(path, ec);
    if (index_ != nullptr && !ec && stamp == indexed_) {
      return;
    }
    index_.reset();
    error_.clear();
    if (filepath_.empty()) {
      return;
    }
    auto index = pj_rerun::buildIndex(filepath_);
    if (index) {
      index_ = std::move(*index);
      indexed_ = std::move(stamp);
    } else {
      error_ = index.error();
    }
  }

  static std::string describe(pj_rerun::TimelineKind kind) {
    switch (kind) {
      case pj_rerun::TimelineKind::kTimestamp:
        return "date and time";
      case pj_rerun::TimelineKind::kDuration:
        return "elapsed time";
      case pj_rerun::TimelineKind::kSequence:
        break;
    }
    return "sequence";
  }

  [[nodiscard]] std::string statusText() const {
    if (index_ == nullptr) {
      return error_.empty() ? "No file" : "Cannot read this file: " + error_;
    }
    size_t entities = 0;
    for (const auto& recording : index_->recordings) {
      entities += recording.entities.size();
    }
    std::string text =
        std::to_string(index_->recordings.size()) + " recording(s), " + std::to_string(entities) + " entities";
    for (const auto& problem : index_->problems) {
      text += "\nWarning: " + problem;
    }
    return text;
  }

  std::string filepath_;
  std::string timeline_;
  int max_array_size_ = kDefaultMaxArraySize;
  std::shared_ptr<const pj_rerun::RecordingIndex> index_;
  FileStamp indexed_;
  std::string error_;
};

}  // namespace
