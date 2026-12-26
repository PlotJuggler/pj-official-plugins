// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <pj_base/sdk/plugin_data_api.hpp>
#include <pj_base/sdk/service_traits.hpp>
#include <pj_plugins/host/data_source_library.hpp>
#include <pj_plugins/host/service_registry_builder.hpp>
#include <string>
#include <utility>
#include <vector>

/// Records what a data source writes, by name. Lazy objects are fetched on demand, as PlotJuggler does.
class RecordingHost {
 public:
  using Samples = std::vector<std::pair<int64_t, double>>;

  struct Entry {
    int64_t time = 0;
    std::function<std::vector<uint8_t>()> fetch;
  };
  struct ObjectTopic {
    std::string type;  ///< The metadata JSON, or the schema name of a parser binding.
    std::vector<Entry> entries;
  };

  explicit RecordingHost(bool with_objects = true) : with_objects_(with_objects) {}
  RecordingHost(const RecordingHost&) = delete;
  RecordingHost& operator=(const RecordingHost&) = delete;
  ~RecordingHost() {
    for (const auto& release : releases_) {
      release();
    }
  }

  std::map<std::string, Samples> series;             ///< By "topic|field"; text counts as NaN.
  std::map<std::string, ObjectTopic> object_topics;  ///< By topic name.
  std::vector<std::string> messages;
  int64_t stop_after_updates = -1;
  bool stop_in_entity = false;  ///< Asks to stop within the first entity of more than a thousand rows.

  [[nodiscard]] bool reported(const std::string& fragment) const {
    for (const auto& message : messages) {
      if (message.find(fragment) != std::string::npos) {
        return true;
      }
    }
    return false;
  }

  /// Runs an import with `config`; returns the error, empty on success.
  std::string import(const std::string& config);

 private:
  static RecordingHost& self(void* ctx) {
    return *static_cast<RecordingHost*>(ctx);
  }
  static std::string text(PJ_string_view_t view) {
    return {view.data, static_cast<size_t>(view.size)};
  }

  bool with_objects_;
  int64_t updates_ = 0;
  int64_t stop_checks_ = 0;
  std::vector<std::string> topics_;
  std::vector<std::string> fields_;
  std::vector<std::string> object_names_;
  std::vector<std::function<void()>> releases_;
  // Closures live in the plugin: it stays loaded as long as they do.
  PJ::Expected<PJ::DataSourceLibrary> library_ = PJ::DataSourceLibrary::load(std::string(RERUN_SOURCE_PLUGIN_PATH));

  friend struct HostVtables;
};
