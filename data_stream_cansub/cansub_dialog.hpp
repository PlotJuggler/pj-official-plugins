#pragma once

// Where to stream from (the CANsub's host name and CAN channel), its bit rate and how to decode it (an
// optional DBC, its protocol, raw frames for what it does not decode). The stream itself is opened by the
// source on OK: the CANsub serves one client per channel, so the dialog never connects to it. As webCAN, it
// reads the channel's PHY settings over REST to preselect the bit rate, and puts a changed bit rate at once.

#include <chrono>
#include <memory>
#include <pj_can_dbc/j1939.hpp>
#include <pj_plugins/sdk/dialog_plugin_typed.hpp>
#include <string>
#include <string_view>

#include "cansub_phy.hpp"
#include "cansub_rest.hpp"

namespace cansub {

class CansubDialog : public PJ::DialogPluginTyped {
 public:
  static constexpr int kMaxChannel = 4;

  /// The URL the source dials, or empty with the reason in `error` when the host cannot be used.
  [[nodiscard]] std::string url(std::string* error = nullptr) const;
  /// The REST URL of `path` on the CANsub, e.g. "/api/version".
  [[nodiscard]] std::string restUrl(std::string_view path) const;
  /// The channel's key in ChannelClaims.
  [[nodiscard]] std::string channelKey() const {
    return host_ + "/" + std::to_string(channel_);
  }

  [[nodiscard]] const std::string& host() const {
    return host_;
  }
  [[nodiscard]] int channel() const {
    return channel_;
  }
  [[nodiscard]] const std::string& dbcPath() const {
    return dbc_path_;
  }
  [[nodiscard]] pj_can_dbc::CanProtocol protocol() const {
    return protocol_;
  }
  [[nodiscard]] bool rawFrames() const {
    return raw_frames_;
  }
  [[nodiscard]] const PhySelection& phy() const {
    return phy_;
  }

  std::string manifest() const override;
  std::string ui_content() const override;
  std::string widget_data() override;
  std::string saveConfig() const override;
  bool loadConfig(std::string_view config_json) override;
  bool onTextChanged(std::string_view widget_name, std::string_view text) override;
  bool onIndexChanged(std::string_view widget_name, int index) override;
  bool onToggled(std::string_view widget_name, bool checked) override;
  bool onClicked(std::string_view widget_name) override;
  bool onFileSelected(std::string_view widget_name, std::string_view path) override;
  bool onTick() override;
  void onAccepted(std::string_view final_state_json) override;
  void onRejected() override;

 private:
  /// Reads the device's PHY settings after `delay`, e.g. once the user stopped typing the host.
  void readDevice(std::chrono::milliseconds delay = {});
  /// The user changed the PHY: it is put to the device on the next tick.
  void picked();
  /// Handles the answer to call_.
  void answered(const RestResponse& response);

  std::string host_;
  int channel_ = 1;
  std::string dbc_path_;
  pj_can_dbc::CanProtocol protocol_ = pj_can_dbc::CanProtocol::kRaw;
  bool raw_frames_ = true;
  PhySelection phy_;
  /// Set by the user in this dialog session: a device read no longer changes it.
  bool phy_picked_ = false;
  std::string phy_status_;
  /// One REST call at a time, so a read never overtakes a put. The device read (GET /api/version, then the
  /// channel's phy) is due at read_at_. A put is due when apply_ is set: changes made while one is in flight
  /// are sent together once it answered, so the latest choice wins and no stale one is queued.
  enum class Call { kVersion, kReadPhy, kPutPhy };
  std::unique_ptr<RestCall> call_;
  Call call_kind_ = Call::kVersion;
  std::chrono::steady_clock::time_point read_at_ = std::chrono::steady_clock::now();
  bool apply_ = false;
};

}  // namespace cansub
