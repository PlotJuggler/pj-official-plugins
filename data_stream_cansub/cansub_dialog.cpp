#include "cansub_dialog.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>
#include <nlohmann/json.hpp>
#include <pj_plugins/sdk/widget_data.hpp>
#include <string>
#include <vector>

#include "cansub_claims.hpp"

// Generated at configure time.
#include "cansub_dialog_ui.hpp"
#include "cansub_manifest.hpp"

namespace cansub {

namespace {

/// comboProtocol items, in pj_can_dbc::CanProtocol order, and their config names (as data_load_candump).
struct ProtocolName {
  pj_can_dbc::CanProtocol protocol;
  const char* label;
  const char* config;
};
constexpr ProtocolName kProtocols[] = {
    {pj_can_dbc::CanProtocol::kRaw, "Raw CAN", "raw"},
    {pj_can_dbc::CanProtocol::kJ1939, "J1939", "j1939"},
    {pj_can_dbc::CanProtocol::kNmea2000, "NMEA 2000", "nmea2000"},
};

std::string trimmed(std::string_view text) {
  const auto first = text.find_first_not_of(" \t");
  if (first == std::string_view::npos) {
    return {};
  }
  return std::string(text.substr(first, text.find_last_not_of(" \t") - first + 1));
}

/// The host name from what the user typed or pasted, e.g. "https://1c7cdf7e-eth.local/" -> "1c7cdf7e-eth.local":
/// drops a scheme, user info, port, path, query and trailing dot.
std::string hostFrom(std::string_view text) {
  std::string host = trimmed(text);
  if (const auto scheme = host.find("://"); scheme != std::string::npos) {
    host.erase(0, scheme + 3);
  }
  if (const auto end = host.find_first_of("/?#"); end != std::string::npos) {
    host.erase(end);
  }
  if (const auto at = host.rfind('@'); at != std::string::npos) {
    host.erase(0, at + 1);
  }
  if (const auto colon = host.find(':'); colon != std::string::npos) {
    host.erase(colon);
  }
  while (!host.empty() && host.back() == '.') {
    host.pop_back();
  }
  return host;
}

std::string basenameOf(const std::string& path) {
  const auto slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

template <typename T, typename Label>
std::vector<std::string> labels(const std::vector<T>& values, Label label) {
  std::vector<std::string> out;
  for (const T value : values) {
    out.push_back(label(value));
  }
  return out;
}

template <typename T>
int indexOf(const std::vector<T>& values, T value) {
  return static_cast<int>(std::find(values.begin(), values.end(), value) - values.begin());
}

/// Sets `field` to the item picked at `index`, if any.
template <typename T>
bool pick(const std::vector<T>& values, int index, T& field) {
  if (index < 0 || index >= static_cast<int>(values.size())) {
    return false;
  }
  field = values[static_cast<std::size_t>(index)];
  return true;
}

}  // namespace

std::string CansubDialog::url(std::string* error) const {
  const auto fail = [error](const char* reason) {
    if (error != nullptr) {
      *error = reason;
    }
    return std::string{};
  };
  if (host_.empty()) {
    return fail("Enter the CANsub host name, e.g. 1c7cdf7e-eth.local");
  }
  const bool host_chars = std::all_of(host_.begin(), host_.end(), [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '.';
  });
  if (!host_chars) {
    return fail("Enter the CANsub host name, e.g. 1c7cdf7e-eth.local");
  }
  const bool ipv4 = std::all_of(
      host_.begin(), host_.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0 || c == '.'; });
  if (ipv4) {
    // TLS verifies the host name; the device certificate names <id>-eth.local / <id>-usb.local only.
    return fail("Use the host name (<device id>-eth.local or -usb.local): the CANsub certificate does not name its IP");
  }
  return "wss://" + host_ + "/api/can/" + std::to_string(channel_) + "/ws";
}

std::string CansubDialog::restUrl(std::string_view path) const {
  return "https://" + host_ + std::string(path);
}

std::string CansubDialog::manifest() const {
  return kCansubManifest;
}

std::string CansubDialog::ui_content() const {
  return kCansubDialogUi;
}

std::string CansubDialog::widget_data() {
  PJ::WidgetData wd;
  wd.setText("lineEditHost", host_);
  wd.setPlaceholder("lineEditHost", "<device id>-eth.local or <device id>-usb.local");

  std::vector<std::string> channels;
  for (int channel = 1; channel <= kMaxChannel; ++channel) {
    channels.push_back("CAN" + std::to_string(channel));
  }
  wd.setItems("comboChannel", channels);
  wd.setCurrentIndex("comboChannel", channel_ - 1);

  wd.setLabel("labelDbc", dbc_path_.empty() ? "none" : basenameOf(dbc_path_));
  wd.setFilePicker("buttonDbc", "Choose .dbc...", "*.dbc", "Select a DBC file");
  wd.setEnabled("buttonClearDbc", !dbc_path_.empty());

  std::vector<std::string> protocol_labels;
  for (const auto& name : kProtocols) {
    protocol_labels.emplace_back(name.label);
  }
  wd.setItems("comboProtocol", protocol_labels);
  wd.setCurrentIndex("comboProtocol", static_cast<int>(protocol_));
  wd.setChecked("checkRawFrames", raw_frames_);

  const auto nominals = nominalRates();
  const auto datas = dataRates(phy_.nominal);
  const auto sample_points = samplePoints(phy_.nominal, phy_.data);
  wd.setItems("comboNominal", labels(nominals, bitrateLabel));
  wd.setCurrentIndex("comboNominal", indexOf(nominals, phy_.nominal));
  wd.setItems("comboData", labels(datas, bitrateLabel));
  wd.setCurrentIndex("comboData", indexOf(datas, phy_.data));
  wd.setItems("comboSamplePoint", labels(sample_points, samplePointLabel));
  wd.setCurrentIndex("comboSamplePoint", indexOf(sample_points, phy_.sample_point));
  wd.setChecked("checkListenOnly", phy_.listen_only);
  // A stream here holds the channel: the device's settings are in the combos, the status says what OK does.
  wd.setLabel(
      "labelPhy", ChannelClaims::instance().held(channelKey())
                      ? "CAN" + std::to_string(channel_) + " is streaming: changes apply on OK (the stream restarts)"
                      : phy_status_);
  wd.setOkEnabled(!url().empty());
  return wd.toJson();
}

std::string CansubDialog::saveConfig() const {
  nlohmann::json cfg;
  cfg["host"] = host_;
  cfg["channel"] = channel_;
  if (!dbc_path_.empty()) {
    cfg["dbc"] = dbc_path_;
  }
  cfg["protocol"] = kProtocols[static_cast<std::size_t>(protocol_)].config;
  cfg["raw_frames"] = raw_frames_;
  cfg["nominal_bitrate"] = phy_.nominal;
  cfg["data_bitrate"] = phy_.data;
  cfg["sample_point"] = phy_.sample_point / 100.0;
  cfg["listen_only"] = phy_.listen_only;
  return cfg.dump();
}

bool CansubDialog::loadConfig(std::string_view config_json) {
  const auto cfg = nlohmann::json::parse(config_json, nullptr, false);
  if (!cfg.is_object()) {
    return false;
  }
  const auto string_or = [&cfg](const char* key, std::string fallback) {
    const auto it = cfg.find(key);
    return it != cfg.end() && it->is_string() ? it->get<std::string>() : fallback;
  };
  host_ = hostFrom(string_or("host", host_));
  if (const auto it = cfg.find("channel"); it != cfg.end() && it->is_number_integer()) {
    channel_ = std::clamp(it->get<int>(), 1, kMaxChannel);
  }
  dbc_path_ = string_or("dbc", "");
  protocol_ = pj_can_dbc::CanProtocol::kRaw;
  const std::string protocol = string_or("protocol", "raw");
  for (const auto& name : kProtocols) {
    if (protocol == name.config) {
      protocol_ = name.protocol;
    }
  }
  if (const auto it = cfg.find("raw_frames"); it != cfg.end() && it->is_boolean()) {
    raw_frames_ = it->get<bool>();
  }
  const PhySelection defaults;
  phy_ = resolve(
      {cfg.value("nominal_bitrate", defaults.nominal), cfg.value("data_bitrate", defaults.data),
       static_cast<int>(std::lround(cfg.value("sample_point", defaults.sample_point / 100.0) * 100)),
       cfg.value("listen_only", defaults.listen_only)});
  readDevice();
  return true;
}

bool CansubDialog::onTextChanged(std::string_view widget_name, std::string_view text) {
  if (widget_name != "lineEditHost") {
    return false;
  }
  host_ = hostFrom(text);
  readDevice(std::chrono::milliseconds(500));
  return true;
}

bool CansubDialog::onIndexChanged(std::string_view widget_name, int index) {
  if (widget_name == "comboChannel" && index >= 0 && index < kMaxChannel) {
    channel_ = index + 1;
    readDevice();
    return true;
  }
  const bool phy_changed =
      (widget_name == "comboNominal" && pick(nominalRates(), index, phy_.nominal)) ||
      (widget_name == "comboData" && pick(dataRates(phy_.nominal), index, phy_.data)) ||
      (widget_name == "comboSamplePoint" && pick(samplePoints(phy_.nominal, phy_.data), index, phy_.sample_point));
  if (phy_changed) {
    phy_ = resolve(phy_);
    picked();
    return true;
  }
  if (widget_name == "comboProtocol" && index >= 0 && index < static_cast<int>(std::size(kProtocols))) {
    protocol_ = kProtocols[static_cast<std::size_t>(index)].protocol;
    return true;
  }
  return false;
}

bool CansubDialog::onToggled(std::string_view widget_name, bool checked) {
  if (widget_name == "checkListenOnly") {
    phy_.listen_only = checked;
    picked();
    return true;
  }
  if (widget_name != "checkRawFrames") {
    return false;
  }
  raw_frames_ = checked;
  return true;
}

bool CansubDialog::onClicked(std::string_view widget_name) {
  if (widget_name != "buttonClearDbc") {
    return false;
  }
  dbc_path_.clear();
  return true;
}

bool CansubDialog::onFileSelected(std::string_view widget_name, std::string_view path) {
  if (widget_name != "buttonDbc") {
    return false;
  }
  dbc_path_ = std::string(path);
  return true;
}

void CansubDialog::readDevice(std::chrono::milliseconds delay) {
  if (call_ && call_kind_ != Call::kPutPhy) {
    call_.reset();  // a read of the previous host or channel
  }
  read_at_ = std::chrono::steady_clock::now() + delay;
  apply_ = false;  // a choice is put to the device it was made for
}

void CansubDialog::picked() {
  phy_picked_ = true;
  apply_ = true;
}

bool CansubDialog::onTick() {
  if (call_) {
    const auto response = call_->poll();
    if (!response) {
      return false;
    }
    call_.reset();
    answered(*response);
    return !call_;  // the version answer is followed by the phy read
  }
  if (url().empty()) {
    return false;
  }
  const std::string channel = "/api/can/" + std::to_string(channel_);
  if (apply_ && ChannelClaims::instance().held(channelKey())) {
    apply_ = false;  // the CANsub would refuse it; the stream OK starts takes the channel over and puts the PHY first
  } else if (apply_) {
    // As webCAN: every change is put at once, with the whole PHY.
    apply_ = false;
    call_kind_ = Call::kPutPhy;
    call_ = std::make_unique<RestCall>("PUT", restUrl(channel + "/phy"), phyJson(phy_));
  } else if (read_at_ <= std::chrono::steady_clock::now()) {
    read_at_ = std::chrono::steady_clock::time_point::max();
    call_kind_ = Call::kVersion;
    call_ = std::make_unique<RestCall>("GET", restUrl("/api/version"));
  }
  return false;
}

void CansubDialog::answered(const RestResponse& response) {
  if (call_kind_ == Call::kPutPhy) {
    // 500 is the CANsub refusing a channel another client streams; the source puts the PHY again on connect.
    phy_status_ = response.status == 200 ? "Applied to the device"
                  : response.status == 500
                      ? "Not applied: CAN" + std::to_string(channel_) + " is in use by another client"
                  : response.status == 0 ? "Not applied: device not reachable: " + response.body
                                         : "Not applied: the CANsub answered HTTP " + std::to_string(response.status);
  } else if (response.status != 200) {
    phy_status_ = response.status == 0 ? "Device not reachable: " + response.body
                                       : "Device answered HTTP " + std::to_string(response.status);
  } else if (call_kind_ == Call::kVersion) {
    if (apiVersionSupported(response.body)) {
      call_kind_ = Call::kReadPhy;
      call_ = std::make_unique<RestCall>("GET", restUrl("/api/can/" + std::to_string(channel_) + "/phy"));
    } else {
      phy_status_ = "CANsub API " + response.body + " is not supported";
    }
  } else if (const auto device = selectionFromPhyJson(response.body)) {
    if (!phy_picked_) {
      phy_ = *device;
    }
    phy_status_ = "Read from device: " + bitrateLabel(device->nominal) + " / " + bitrateLabel(device->data) + " / " +
                  samplePointLabel(device->sample_point) + (device->listen_only ? ", listen only" : "");
  } else {
    phy_status_ = "Device timing not in the list: pick a bit rate";
  }
}

void CansubDialog::onAccepted(std::string_view /*final_state_json*/) {
  phy_picked_ = false;
  readDevice();
}

void CansubDialog::onRejected() {
  phy_picked_ = false;
  readDevice();
}

}  // namespace cansub
