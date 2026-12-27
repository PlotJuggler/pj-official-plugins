// SPDX-License-Identifier: MIT
#include "recording_host.hpp"

#include <pj_base/data_source_protocol.h>

#include <limits>

namespace {

double toDouble(const PJ_scalar_value_t& value) {
  switch (value.type) {
    case PJ_PRIMITIVE_TYPE_FLOAT32:
      return static_cast<double>(value.data.as_float32);
    case PJ_PRIMITIVE_TYPE_FLOAT64:
      return value.data.as_float64;
    case PJ_PRIMITIVE_TYPE_INT32:
      return value.data.as_int32;
    case PJ_PRIMITIVE_TYPE_INT64:
      return static_cast<double>(value.data.as_int64);
    case PJ_PRIMITIVE_TYPE_UINT8:
      return value.data.as_uint8;
    case PJ_PRIMITIVE_TYPE_UINT32:
      return value.data.as_uint32;
    default:
      return std::numeric_limits<double>::quiet_NaN();
  }
}

}  // namespace

struct HostVtables {
  static PJ_source_write_host_vtable_t write() {
    PJ_source_write_host_vtable_t vtable{};
    vtable.abi_version = PJ_PLUGIN_DATA_API_VERSION;
    vtable.struct_size = sizeof(vtable);
    vtable.ensure_topic = [](void* ctx, PJ_string_view_t name, PJ_topic_handle_t* out, PJ_error_t*) noexcept {
      auto& host = RecordingHost::self(ctx);
      host.topics_.push_back(RecordingHost::text(name));
      *out = PJ_topic_handle_t{static_cast<uint32_t>(host.topics_.size() - 1)};
      return true;
    };
    vtable.ensure_field = [](void* ctx, PJ_topic_handle_t topic, PJ_string_view_t name, PJ_primitive_type_t,
                             PJ_field_handle_t* out, PJ_error_t*) noexcept {
      auto& host = RecordingHost::self(ctx);
      host.fields_.push_back(host.topics_[topic.id] + "|" + RecordingHost::text(name));
      *out = PJ_field_handle_t{topic, static_cast<uint32_t>(host.fields_.size() - 1)};
      return true;
    };
    vtable.append_bound_record = [](void* ctx, PJ_topic_handle_t, int64_t time, const PJ_bound_field_value_t* values,
                                    uint64_t count, PJ_error_t*) noexcept {
      auto& host = RecordingHost::self(ctx);
      for (uint64_t i = 0; i < count; ++i) {
        host.series[host.fields_[values[i].field.id]].emplace_back(time, toDouble(values[i].value));
      }
      return true;
    };
    return vtable;
  }

  static PJ_object_write_host_vtable_t objects() {
    PJ_object_write_host_vtable_t vtable{};
    vtable.abi_version = PJ_PLUGIN_DATA_API_VERSION;
    vtable.struct_size = sizeof(vtable);
    vtable.register_topic = [](void* ctx, PJ_string_view_t name, PJ_string_view_t metadata,
                               PJ_object_topic_handle_t* out, PJ_error_t*) noexcept {
      return add(RecordingHost::self(ctx), RecordingHost::text(name), RecordingHost::text(metadata), out->id);
    };
    vtable.push_owned = [](void* ctx, PJ_object_topic_handle_t topic, int64_t time, const uint8_t* data, uint64_t size,
                           PJ_error_t*) noexcept {
      entries(ctx, topic.id).push_back({time, [bytes = std::vector<uint8_t>(data, data + size)] { return bytes; }});
      return true;
    };
    vtable.push_lazy = [](void* ctx, PJ_object_topic_handle_t topic, int64_t time, PJ_lazy_fetch_fn_t fetch,
                          void* fetch_ctx, void (*destroy)(void*), PJ_error_t*) noexcept {
      entries(ctx, topic.id).push_back({time, [fetch, fetch_ctx] {
                                          const uint8_t* data = nullptr;
                                          uint64_t size = 0;
                                          return fetch(fetch_ctx, &data, &size)
                                                     ? std::vector<uint8_t>(data, data + size)
                                                     : std::vector<uint8_t>{};
                                        }});
      RecordingHost::self(ctx).releases_.push_back([destroy, fetch_ctx] { destroy(fetch_ctx); });
      return true;
    };
    return vtable;
  }

  static PJ_data_source_runtime_host_vtable_t runtime() {
    PJ_data_source_runtime_host_vtable_t vtable{};
    vtable.protocol_version = 1;
    vtable.struct_size = sizeof(vtable);
    vtable.report_message = [](void* ctx, PJ_data_source_message_level_t, PJ_string_view_t message) noexcept {
      RecordingHost::self(ctx).messages.push_back(RecordingHost::text(message));
    };
    vtable.progress_start = [](void*, PJ_string_view_t, uint64_t, bool, PJ_error_t*) noexcept { return true; };
    vtable.progress_update = [](void* ctx, uint64_t) noexcept {
      auto& host = RecordingHost::self(ctx);
      return ++host.updates_ != host.stop_after_updates;
    };
    vtable.progress_finish = [](void*) noexcept {};
    // Asked once after each progress update; any more is from within an entity.
    vtable.is_stop_requested = [](void* ctx) noexcept {
      auto& host = RecordingHost::self(ctx);
      return ++host.stop_checks_ > host.updates_ && host.stop_in_entity;
    };
    vtable.notify_state = [](void*, PJ_data_source_state_t) noexcept {};
    vtable.ensure_parser_binding = [](void* ctx, const PJ_parser_binding_request_t* request,
                                      PJ_parser_binding_handle_t* out, PJ_error_t*) noexcept {
      return add(
          RecordingHost::self(ctx), RecordingHost::text(request->topic_name), RecordingHost::text(request->type_name),
          out->id);
    };
    vtable.push_message = [](void* ctx, PJ_parser_binding_handle_t binding, int64_t time,
                             PJ_message_data_fetcher_t fetcher, PJ_error_t*) noexcept {
      entries(ctx, binding.id).push_back({time, [fetcher] {
                                            PJ_payload_t payload{};
                                            PJ_error_t error{};
                                            std::vector<uint8_t> bytes;
                                            if (fetcher.fetchMessageData(fetcher.ctx, &payload, &error)) {
                                              bytes.assign(payload.data, payload.data + payload.size);
                                              if (payload.anchor.release != nullptr) {
                                                payload.anchor.release(payload.anchor.ctx);
                                              }
                                            }
                                            return bytes;
                                          }});
      RecordingHost::self(ctx).releases_.push_back([fetcher] {
        if (fetcher.release != nullptr) {
          fetcher.release(fetcher.ctx);
        }
      });
      return true;
    };
    return vtable;
  }

 private:
  static bool add(RecordingHost& host, std::string name, std::string type, uint32_t& id) {
    id = static_cast<uint32_t>(host.object_names_.size());
    host.object_names_.push_back(name);
    return host.object_topics.emplace(std::move(name), RecordingHost::ObjectTopic{std::move(type), {}}).second;
  }
  static std::vector<RecordingHost::Entry>& entries(void* ctx, uint32_t id) {
    auto& host = RecordingHost::self(ctx);
    return host.object_topics.at(host.object_names_[id]).entries;
  }
};

std::string RecordingHost::import(const std::string& config) {
  static const auto kWrite = HostVtables::write();
  static const auto kObjects = HostVtables::objects();
  static const auto kRuntime = HostVtables::runtime();
  if (!library_) {
    return "load: " + library_.error();
  }
  auto handle = library_->createHandle();
  PJ::ServiceRegistryBuilder registry;
  registry.registerService<PJ::sdk::SourceWriteHostService>(PJ_source_write_host_t{.ctx = this, .vtable = &kWrite});
  if (with_objects_) {
    registry.registerService<PJ::sdk::SourceObjectWriteHostService>(
        PJ_object_write_host_t{.ctx = this, .vtable = &kObjects});
  }
  registry.registerService<PJ::sdk::DataSourceRuntimeHostService>(
      PJ_data_source_runtime_host_t{.ctx = this, .vtable = &kRuntime});
  if (auto status = handle.bind(registry.view()); !status) {
    return "bind: " + status.error();
  }
  if (auto status = handle.loadConfig(config); !status) {
    return "loadConfig: " + status.error();
  }
  if (auto status = handle.start(); !status) {
    return "start: " + status.error();
  }
  return {};
}
